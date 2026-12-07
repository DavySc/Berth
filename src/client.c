#include "client.h"
#include "link.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SESSIONS 8       /* numbered sessions: one per window */
#define ATTACH_MS 10000

static Link *link;
static HWND window;
static HANDLE reader, busy_answered;
static volatile LONG busy_count, leaving;
static int next_id = 1;
static char sent_layout[WORKSPACE_MAX_TEXT];
static size_t sent_layout_len;

int client_new_id(void) { return next_id++; }

void client_send(const WireMsg *m, const void *data, size_t len) {
  if (link) link_send(link, m, data, len);
}

void client_config(const Settings *s) {
  static char text[16384];
  size_t n = settings_format(s, text, sizeof text);
  WireMsg m = { .type = MSG_CONFIG };
  if (n) client_send(&m, text, n);
}

/* Travels as one more line of the settings, so that a host from before this
 * existed ignores it (and starts the pane in the home folder). */
void client_start_folder(const Settings *s, const char *folder) {
  static char text[16384 + 2048];
  size_t n = settings_format(s, text, 16384);
  if (!n) return;
  int more = _snprintf_s(text + n, sizeof text - n, _TRUNCATE, "\nstart_folder=%s\n", folder);
  if (more <= 0) return;
  WireMsg m = { .type = MSG_CONFIG };
  client_send(&m, text, n + (size_t)more);
}

void client_layout(const char *text, size_t len) {
  if (!len || len > sizeof sent_layout ||
      (len == sent_layout_len && memcmp(text, sent_layout, len) == 0))
    return;
  memcpy(sent_layout, text, len);
  sent_layout_len = len;
  WireMsg m = { .type = MSG_LAYOUT };
  client_send(&m, text, len);
}

static DWORD WINAPI reader_main(LPVOID arg) {
  (void)arg;
  uint8_t type = 0, *buf = NULL;
  size_t cap = 0;
  uint32_t len = 0;
  WireMsg m;
  while (link_recv(link, &type, &buf, &cap, &len, WIRE_MAX_TO_VIEW, INFINITE)) {
    if (!wire_parse(type, buf, len, &m)) break;
    switch (m.type) {
      case MSG_DATA: pane_feed((int)m.id, m.data, m.len); break;
      case MSG_EXITED: pane_report_exit((int)m.id, m.value); break;
      case MSG_FAILED: PostMessageW(window, WM_APP_FAILED, (WPARAM)m.id, 0); break;
      case MSG_BUSY_REPLY:
        InterlockedExchange(&busy_count, (LONG)m.value);
        SetEvent(busy_answered);
        break;
      default: break;
    }
  }
  free(buf);
  if (!InterlockedCompareExchange(&leaving, 0, 0)) PostMessageW(window, WM_APP_LOST, 0, 0);
  return 0;
}

/* Receives what the host holds. Returns the welcome status, or -1 if the
 * connection failed. Takes the pipe. */
static int try_attach(HANDLE pipe, HWND hwnd, const Settings *s, Attached *out) {
  Link *l = link_new(pipe);
  if (!l) return -1;
  uint8_t type = 0, *buf = NULL;
  size_t cap = 0;
  uint32_t len = 0;
  WireMsg m;
  int status = -1;
  WireMsg hello = { .type = MSG_HELLO, .protocol = WIRE_PROTOCOL, .value = HELLO_ATTACH };
  if (!link_send(l, &hello, NULL, 0) ||
      !link_recv(l, &type, &buf, &cap, &len, WIRE_MAX_TO_VIEW, ATTACH_MS) ||
      type != MSG_WELCOME || !wire_parse(type, buf, len, &m))
    goto done;
  if (m.protocol != WIRE_PROTOCOL || m.value != WELCOME_OK) {
    status = m.protocol != WIRE_PROTOCOL ? WELCOME_WRONG_VERSION : (int)m.value;
    goto done;
  }
  next_id = m.next_id > 0 && m.next_id < 999999999u ? (int)m.next_id : 1;
  link = l;
  client_config(s);

  static PaneState state;
  while (link_recv(l, &type, &buf, &cap, &len, WIRE_MAX_TO_VIEW, ATTACH_MS) &&
         wire_parse(type, buf, len, &m)) {
    if (m.type == MSG_END) { status = WELCOME_OK; break; }
    if (m.type == MSG_PANE) {
      if (!wire_state(m.data, m.len, &state)) break;
      pane_adopt(hwnd, (int)m.id, m.cols, m.rows, s, &state, m.exited != 0, m.value);
    } else if (m.type == MSG_SNAPSHOT) {
      Pane *p = pane_by_id((int)m.id);
      if (p) pane_restore(p, m.data, m.len, s);
    } else if (m.type == MSG_DATA) {
      /* a pane sent earlier keeps producing output while the rest arrives */
      pane_feed((int)m.id, m.data, m.len);
    } else if (m.type == MSG_EXITED) {
      pane_report_exit((int)m.id, m.value);
    } else if (m.type == MSG_LAYOUT && m.len <= sizeof out->layout) {
      if (m.len) memcpy(out->layout, m.data, m.len);
      out->layout_len = m.len;
    }
  }
done:
  free(buf);
  if (status != WELCOME_OK) {
    link = NULL;
    link_free(l);
    pane_destroy_all();
  }
  return status;
}

static bool spawn_host(const wchar_t *session) {
  wchar_t exe[MAX_PATH], cmd[MAX_PATH + 80], home[MAX_PATH];
  DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
  if (!n || n >= MAX_PATH) return false;
  _snwprintf_s(cmd, MAX_PATH + 80, _TRUNCATE, L"\"%ls\" --host --session %ls", exe, session);
  DWORD hn = GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH);
  STARTUPINFOW si = { sizeof si };
  PROCESS_INFORMATION pi;
  /* Outlive whatever started us: leave its job object if that is allowed. */
  DWORD flags[2] = { DETACHED_PROCESS | CREATE_BREAKAWAY_FROM_JOB, DETACHED_PROCESS };
  for (int i = 0; i < 2; i++) {
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, flags[i], NULL,
                        hn && hn < MAX_PATH ? home : NULL, &si, &pi))
      continue;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
  }
  return false;
}

bool client_attach(const wchar_t *session, HWND hwnd, const Settings *s, Attached *out) {
  window = hwnd;
  memset(out, 0, sizeof *out);
  busy_answered = CreateEventW(NULL, FALSE, FALSE, NULL);
  if (!busy_answered) return false;

  /* twice: a host with nothing left may be exiting just as we knock */
  for (int attempt = 0; attempt < 2 && !link; attempt++) {
    wchar_t slot[33], name[256], spare[33] = L"";
    int count = session ? 1 : SESSIONS;
    for (int i = 0; i < count && !link; i++) {
      if (session) wcsncpy_s(slot, 33, session, _TRUNCATE);
      else _snwprintf_s(slot, 33, _TRUNCATE, L"%d", i + 1);
      if (!link_pipe_name(slot, name, 256)) return false;
      HANDLE pipe = link_connect(name);
      if (pipe == INVALID_HANDLE_VALUE) {
        if (GetLastError() == ERROR_FILE_NOT_FOUND && !spare[0]) wcscpy_s(spare, 33, slot);
        continue;
      }
      if (try_attach(pipe, hwnd, s, out) == WELCOME_WRONG_VERSION) out->old_host = true;
    }
    if (link || !spare[0] || !link_pipe_name(spare, name, 256) || !spawn_host(spare)) continue;
    for (int wait = 0; wait < 500 && !link; wait++) {
      HANDLE pipe = link_connect(name);
      if (pipe == INVALID_HANDLE_VALUE) { Sleep(10); continue; }
      try_attach(pipe, hwnd, s, out);
      break;
    }
  }
  if (!link) return false;
  reader = CreateThread(NULL, 0, reader_main, NULL, 0, NULL);
  return reader != NULL;
}

int client_busy(void) {
  if (!link) return 0;
  ResetEvent(busy_answered);
  WireMsg m = { .type = MSG_BUSY };
  client_send(&m, NULL, 0);
  return WaitForSingleObject(busy_answered, 1000) == WAIT_OBJECT_0 ? (int)busy_count : 0;
}

void client_detach(bool end_sessions) {
  if (!link) return;
  InterlockedExchange(&leaving, 1);
  if (end_sessions) {
    WireMsg m = { .type = MSG_SHUTDOWN };
    client_send(&m, NULL, 0);
    /* the host closes the connection once the programs are gone */
    if (reader) WaitForSingleObject(reader, 5000);
  }
  link_flush(link, 2000);
  link_break(link);
  if (reader) {
    WaitForSingleObject(reader, INFINITE);
    CloseHandle(reader);
    reader = NULL;
  }
  link_free(link);
  link = NULL;
}

void client_kill(const wchar_t *session) {
  for (int i = 0; i < (session ? 1 : SESSIONS); i++) {
    wchar_t slot[33], name[256];
    if (session) wcsncpy_s(slot, 33, session, _TRUNCATE);
    else _snwprintf_s(slot, 33, _TRUNCATE, L"%d", i + 1);
    if (!link_pipe_name(slot, name, 256)) continue;
    HANDLE pipe = link_connect(name);
    Link *l = pipe != INVALID_HANDLE_VALUE ? link_new(pipe) : NULL;
    if (!l) continue;
    WireMsg m = { .type = MSG_HELLO, .protocol = WIRE_PROTOCOL, .value = HELLO_SHUTDOWN };
    if (link_send(l, &m, NULL, 0)) {
      uint8_t type = 0, *buf = NULL;
      size_t cap = 0;
      uint32_t len = 0;
      link_recv(l, &type, &buf, &cap, &len, WIRE_MAX_TO_VIEW, 5000); /* until it hangs up */
      free(buf);
    }
    link_free(l);
  }
}
