#include "link.h"
#include "check.h"
#include "queue.h"
#include <aclapi.h>
#include <sddl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define QUEUE_MAX ((size_t)WIRE_MAX_TO_VIEW + 64u * 1024u * 1024u)

struct Link {
  HANDLE pipe;
  HANDLE stop;             /* manual reset: set once, wakes everything */
  HANDLE read_event, write_event;
  HANDLE writer;
  HANDLE peer;             /* the process at the other end, if watched */
  Queue out;               /* frames for the writer; stopped: the link is broken */
  SRWLOCK note;            /* guards the three below */
  void (*fn)(void *ctx);
  void *ctx;
  uint64_t mark;
};

static void fire_if_written(Link *l) {
  void (*fn)(void *) = NULL;
  void *ctx = NULL;
  AcquireSRWLockExclusive(&l->note);
  if (l->fn && queue_finished(&l->out) >= l->mark) {
    fn = l->fn;
    ctx = l->ctx;
    l->fn = NULL;
  }
  ReleaseSRWLockExclusive(&l->note);
  if (fn) fn(ctx);
}

void link_when_written(Link *l, void (*fn)(void *ctx), void *ctx) {
  AcquireSRWLockExclusive(&l->note);
  l->fn = fn;
  l->ctx = ctx;
  l->mark = queue_pushed(&l->out);
  ReleaseSRWLockExclusive(&l->note);
  fire_if_written(l);
}

void link_watch_peer(Link *l) {
  ULONG pid = 0;
  if (!l->peer && GetNamedPipeClientProcessId(l->pipe, &pid)) l->peer = OpenProcess(SYNCHRONIZE, FALSE, pid);
}

bool link_peer_alive(const Link *l) {
  return !l->peer || WaitForSingleObject(l->peer, 0) == WAIT_TIMEOUT;
}

/* One overlapped read or write that also gives up when the link is broken. */
static bool transfer(Link *l, bool write, void *buf, DWORD n, DWORD *done, DWORD timeout) {
  OVERLAPPED ov = { 0 };
  ov.hEvent = write ? l->write_event : l->read_event;
  *done = 0;
  BOOL ok = write ? WriteFile(l->pipe, buf, n, NULL, &ov) : ReadFile(l->pipe, buf, n, NULL, &ov);
  if (!ok && GetLastError() != ERROR_IO_PENDING) return false;
  HANDLE wait[2] = { ov.hEvent, l->stop };
  if (!ok && WaitForMultipleObjects(2, wait, FALSE, timeout) != WAIT_OBJECT_0) {
    CancelIoEx(l->pipe, &ov);
    GetOverlappedResult(l->pipe, &ov, done, TRUE); /* ov must not outlive this */
    return false;
  }
  return GetOverlappedResult(l->pipe, &ov, done, TRUE) && *done > 0;
}

static DWORD WINAPI writer_main(LPVOID arg) {
  Link *l = arg;
  const uint8_t *batch;
  size_t len;
  while ((len = queue_take(&l->out, &batch, INFINITE)) != 0) {
    for (size_t off = 0; off < len;) {
      DWORD chunk = len - off > 0x10000u ? 0x10000u : (DWORD)(len - off), done = 0;
      if (!transfer(l, true, (void *)(batch + off), chunk, &done, INFINITE)) {
        link_break(l);
        return 0;
      }
      off += done;
      queue_done(&l->out, done);
      fire_if_written(l);
    }
  }
  return 0;
}

Link *link_new(HANDLE pipe) {
  Link *l = calloc(1, sizeof *l);
  if (!l) { CloseHandle(pipe); return NULL; }
  l->pipe = pipe;
  queue_init(&l->out, QUEUE_MAX);
  InitializeSRWLock(&l->note);
  l->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
  l->read_event = CreateEventW(NULL, TRUE, FALSE, NULL);
  l->write_event = CreateEventW(NULL, TRUE, FALSE, NULL);
  if (l->stop && l->read_event && l->write_event)
    l->writer = CreateThread(NULL, 0, writer_main, l, 0, NULL);
  if (!l->writer) { link_free(l); return NULL; }
  return l;
}

bool link_send(Link *l, const WireMsg *m, const void *data, size_t len) {
  uint8_t head[WIRE_HEADER + WIRE_MAX_PAYLOAD_FIXED];
  size_t fixed = wire_fixed(m, head + WIRE_HEADER);
  ASSERT(fixed <= WIRE_MAX_PAYLOAD_FIXED);
  if (len > WIRE_MAX_TO_VIEW - fixed) return false;
  wire_header(head, m->type, (uint32_t)(fixed + len));
  bool ok = queue_push(&l->out, head, WIRE_HEADER + fixed, data, len);
  /* a frame silently missing from the stream would corrupt the other end */
  if (!ok) link_break(l);
  return ok;
}

static bool read_exact(Link *l, uint8_t *buf, size_t n, DWORD timeout) {
  for (size_t off = 0; off < n;) {
    DWORD chunk = n - off > 0x10000u ? 0x10000u : (DWORD)(n - off), done = 0;
    if (!transfer(l, false, buf + off, chunk, &done, timeout)) return false;
    off += done;
  }
  return true;
}

int link_recv(Link *l, uint8_t *type, uint8_t **buf, size_t *cap, uint32_t *len,
              uint32_t max, DWORD timeout) {
  uint8_t head[WIRE_HEADER];
  if (!read_exact(l, head, sizeof head, timeout)) return 0;
  wire_read_header(head, type, len);
  if (*len > max) return 0;
  if (*len > *cap) {
    size_t want = *len < 0x10000u ? 0x10000u : *len;
    uint8_t *grown = realloc(*buf, want);
    if (!grown) return 0;
    *buf = grown;
    *cap = want;
  }
  return read_exact(l, *buf, *len, timeout) ? 1 : 0;
}

size_t link_pending(Link *l) { return queue_pending(&l->out); }

bool link_flush(Link *l, DWORD timeout) { return queue_wait_below(&l->out, 0, timeout); }

void link_break(Link *l) {
  queue_stop(&l->out);
  SetEvent(l->stop);
}

void link_free(Link *l) {
  if (!l) return;
  if (l->writer) {
    link_break(l);
    WaitForSingleObject(l->writer, INFINITE);
    CloseHandle(l->writer);
  }
  if (l->pipe) CloseHandle(l->pipe);
  if (l->peer) CloseHandle(l->peer);
  if (l->stop) CloseHandle(l->stop);
  if (l->read_event) CloseHandle(l->read_event);
  if (l->write_event) CloseHandle(l->write_event);
  queue_free(&l->out);
  free(l);
}

/* ------------------------------------------------------------------ who may talk
 * The pipe carries keystrokes into your shells, so: only the current user may
 * open it, never from another machine, an elevated host is only reachable by
 * elevated windows, and a window checks the pipe it opened is really yours
 * (another account could have created the name first). */
typedef struct {
  BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
  bool elevated;
} Who;

#ifdef BERTH_TESTING
bool link_test_fail_identity; /* tests only: make who_am_i fail, as a broken token would */
#endif

static bool who_am_i(Who *w) {
#ifdef BERTH_TESTING
  if (link_test_fail_identity) return false;
#endif
  HANDLE token = NULL;
  TOKEN_ELEVATION el = { 0 };
  DWORD n = 0;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
  bool ok = GetTokenInformation(token, TokenUser, w->user, sizeof w->user, &n) &&
            GetTokenInformation(token, TokenElevation, &el, sizeof el, &n);
  w->elevated = el.TokenIsElevated != 0;
  CloseHandle(token);
  return ok;
}

bool link_session_ok(const wchar_t *session) {
  size_t n = 0;
  for (; session[n]; n++) {
    wchar_t c = session[n];
    if (!((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') ||
          c == L'-' || c == L'_') || n >= 32)
      return false;
  }
  return n > 0;
}

bool link_pipe_name(const wchar_t *session, wchar_t *out, size_t cap) {
  Who w;
  wchar_t *sid = NULL;
  if (!link_session_ok(session) || !who_am_i(&w) ||
      !ConvertSidToStringSidW(((TOKEN_USER *)w.user)->User.Sid, &sid))
    return false;
  int n = _snwprintf_s(out, cap, _TRUNCATE, L"\\\\.\\pipe\\berth-%ls%ls-%ls",
                       sid, w.elevated ? L"-admin" : L"", session);
  LocalFree(sid);
  return n > 0;
}

HANDLE link_listen(const wchar_t *name, bool first) {
  Who w;
  wchar_t *sid = NULL;
  wchar_t sddl[400];
  PSECURITY_DESCRIPTOR sd = NULL;
  HANDLE pipe = INVALID_HANDLE_VALUE;
  if (!who_am_i(&w) || !ConvertSidToStringSidW(((TOKEN_USER *)w.user)->User.Sid, &sid))
    return NULL; /* the same answer as every other failure: callers test for NULL */
  /* owner = me; full access for me and nobody else; high integrity if elevated */
  _snwprintf_s(sddl, 400, _TRUNCATE, L"O:%lsD:P(A;;GA;;;%ls)%ls", sid, sid,
               w.elevated ? L"S:(ML;;NWNR;;;HI)" : L"");
  LocalFree(sid);
  if (ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, NULL)) {
    SECURITY_ATTRIBUTES sa = { sizeof sa, sd, FALSE };
    pipe = CreateNamedPipeW(name,
                            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
                            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_REJECT_REMOTE_CLIENTS,
                            PIPE_UNLIMITED_INSTANCES, 1u << 20, 1u << 20, 0, &sa);
    LocalFree(sd);
  }
  return pipe == INVALID_HANDLE_VALUE ? NULL : pipe;
}

HANDLE link_connect(const wchar_t *name) {
  HANDLE pipe;
  for (int tries = 0;; tries++) {
    /* identification only: whoever answers must not be able to act as us */
    pipe = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                       FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
    if (pipe != INVALID_HANDLE_VALUE) break;
    if (GetLastError() != ERROR_PIPE_BUSY || tries >= 50) return INVALID_HANDLE_VALUE;
    WaitNamedPipeW(name, 100);
  }
  Who w;
  PSID owner = NULL;
  PSECURITY_DESCRIPTOR sd = NULL;
  bool mine = who_am_i(&w) &&
              GetSecurityInfo(pipe, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION, &owner, NULL,
                              NULL, NULL, &sd) == ERROR_SUCCESS &&
              owner && EqualSid(owner, ((TOKEN_USER *)w.user)->User.Sid);
  if (sd) LocalFree(sd);
  if (!mine) {
    CloseHandle(pipe);
    SetLastError(ERROR_ACCESS_DENIED);
    return INVALID_HANDLE_VALUE;
  }
  return pipe;
}
