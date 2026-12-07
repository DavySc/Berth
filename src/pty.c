#include "pty.h"
#include "check.h"
#include <stdlib.h>
#include <string.h>

#define INPUT_QUEUE_MAX (64u * 1024u * 1024u)

/* Which ConPTY: the one in Windows, or Microsoft's newer conpty.dll with its
 * OpenConsole.exe beside berth.exe (vendor\conpty). The newer one moves output
 * about five to ten times faster here (MEASUREMENTS.md). */
typedef struct ConApi {
  HRESULT (WINAPI *create)(COORD, HANDLE, HANDLE, DWORD, HPCON *);
  HRESULT (WINAPI *resize)(HPCON, COORD);
  void (WINAPI *close)(HPCON);
} ConApi;


struct Pty {
  const struct ConApi *api; /* the one that made pc */
  HPCON pc;
  HANDLE in_w, out_r, proc, job, reader, writer, exit_wait;
  PtyEvents ev;

  CRITICAL_SECTION qlock;
  CONDITION_VARIABLE qcv;
  uint8_t *q;
  size_t qlen, qcap;
  bool qstop;
};

void pty_write(Pty *p, const void *data, size_t len) {
  if (!p || !len) return;
  EnterCriticalSection(&p->qlock);
  if (!p->qstop && len <= INPUT_QUEUE_MAX - p->qlen) {
    if (p->qlen + len > p->qcap) {
      size_t cap = p->qcap ? p->qcap : 4096;
      while (cap < p->qlen + len) cap *= 2;
      uint8_t *grown = realloc(p->q, cap);
      if (grown) { p->q = grown; p->qcap = cap; }
    }
    if (p->qlen + len <= p->qcap) {
      memcpy(p->q + p->qlen, data, len);
      p->qlen += len;
      ASSERT(p->qlen <= p->qcap);
      WakeConditionVariable(&p->qcv);
    }
  }
  LeaveCriticalSection(&p->qlock);
}

static DWORD WINAPI writer_main(LPVOID arg) {
  Pty *p = arg;
  for (;;) {
    EnterCriticalSection(&p->qlock);
    while (!p->qlen && !p->qstop) SleepConditionVariableCS(&p->qcv, &p->qlock, INFINITE);
    if (p->qstop) { LeaveCriticalSection(&p->qlock); break; }
    uint8_t *buf = p->q;
    size_t len = p->qlen;
    p->q = NULL;
    p->qlen = p->qcap = 0;
    LeaveCriticalSection(&p->qlock);

    for (size_t off = 0; off < len;) {
      size_t left = len - off;
      DWORD chunk = left > 0x10000u ? 0x10000u : (DWORD)left, done = 0;
      if (!WriteFile(p->in_w, buf + off, chunk, &done, NULL) || !done) break;
      off += done;
    }
    free(buf);
  }
  return 0;
}

static DWORD WINAPI reader_main(LPVOID arg) {
  Pty *p = arg;
  uint8_t *buf = malloc(64 * 1024);
  DWORD n = 0;
  if (!buf) return 1;
  while (ReadFile(p->out_r, buf, 64 * 1024, &n, NULL) && n) p->ev.output(p->ev.ctx, buf, n);
  free(buf);
  return 0;
}

static void CALLBACK on_process_exit(PVOID arg, BOOLEAN timed_out) {
  (void)timed_out;
  Pty *p = arg;
  DWORD code = 0;
  GetExitCodeProcess(p->proc, &code);
  p->ev.exited(p->ev.ctx, code);
}

static ConApi system_api, bundled_api;
static INIT_ONCE api_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK load_apis(PINIT_ONCE once, PVOID arg, PVOID *ctx) {
  (void)once; (void)arg; (void)ctx;
  system_api.create = CreatePseudoConsole;
  system_api.resize = ResizePseudoConsole;
  system_api.close = ClosePseudoConsole;
  bundled_api = system_api; /* used when the files are not there */

  /* By full path, from the exe's own folder only: never a search. */
  wchar_t path[MAX_PATH];
  DWORD n = GetModuleFileNameW(NULL, path, MAX_PATH);
  if (!n || n >= MAX_PATH) return TRUE;
  wchar_t *name = wcsrchr(path, L'\\');
  if (!name) return TRUE;
  name++;
  if (wcscpy_s(name, (size_t)(path + MAX_PATH - name), L"OpenConsole.exe")) return TRUE;
  if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return TRUE;
  if (wcscpy_s(name, (size_t)(path + MAX_PATH - name), L"conpty.dll")) return TRUE;
  HMODULE m = LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!m) return TRUE;

  ConApi a;
  a.create = (HRESULT (WINAPI *)(COORD, HANDLE, HANDLE, DWORD, HPCON *))GetProcAddress(m, "ConptyCreatePseudoConsole");
  a.resize = (HRESULT (WINAPI *)(HPCON, COORD))GetProcAddress(m, "ConptyResizePseudoConsole");
  a.close = (void (WINAPI *)(HPCON))GetProcAddress(m, "ConptyClosePseudoConsole");
  if (a.create && a.resize && a.close) bundled_api = a;
  return TRUE;
}

static bool spawn(Pty *p, const wchar_t *cmdline, const wchar_t *folder, int cols, int rows) {
  HANDLE in_r = NULL, out_w = NULL;
  LPPROC_THREAD_ATTRIBUTE_LIST attrs = NULL;
  bool ok = false;
  PROCESS_INFORMATION pi = { 0 };

  if (!CreatePipe(&in_r, &p->in_w, NULL, 0)) goto cleanup;
  if (!CreatePipe(&p->out_r, &out_w, NULL, 1u << 20)) goto cleanup; /* default is only 4 kB */
  COORD size = { (SHORT)cols, (SHORT)rows };
  if (FAILED(p->api->create(size, in_r, out_w, 0, &p->pc))) { p->pc = NULL; goto cleanup; }

  SIZE_T n = 0;
  InitializeProcThreadAttributeList(NULL, 1, 0, &n);
  attrs = malloc(n);
  if (!attrs || !InitializeProcThreadAttributeList(attrs, 1, 0, &n)) { free(attrs); attrs = NULL; goto cleanup; }
  if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, p->pc, sizeof p->pc, NULL, NULL))
    goto cleanup;

  STARTUPINFOEXW si = { 0 };
  si.StartupInfo.cb = sizeof si;
  si.lpAttributeList = attrs;
  /* Null std handles: otherwise a parent with redirected output leaks it into the child. */
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;

  wchar_t cmd[1024];
  if (wcslen(cmdline) >= 1024) goto cleanup;
  wcscpy_s(cmd, 1024, cmdline); /* CreateProcess may write to it */
  wchar_t home[MAX_PATH];
  DWORD hn = GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH);
  const wchar_t *start = folder ? folder : hn && hn < MAX_PATH ? home : NULL;

  if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED,
                      NULL, start, &si.StartupInfo, &pi))
    goto cleanup;
  p->proc = pi.hProcess;

  /* The job takes the whole process tree down with the pane. */
  p->job = CreateJobObjectW(NULL, NULL);
  if (p->job) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = { 0 };
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(p->job, JobObjectExtendedLimitInformation, &li, sizeof li) ||
        !AssignProcessToJobObject(p->job, pi.hProcess)) {
      CloseHandle(p->job);
      p->job = NULL; /* pty_close then ends the program itself */
    }
  }
  ResumeThread(pi.hThread);
  ok = true;

cleanup:
  if (pi.hThread) CloseHandle(pi.hThread);
  if (attrs) { DeleteProcThreadAttributeList(attrs); free(attrs); }
  if (in_r) CloseHandle(in_r);
  if (out_w) CloseHandle(out_w);
  return ok;
}

bool pty_start(Pty **out, const wchar_t *cmdline, const wchar_t *folder, int cols, int rows, bool bundled,
               PtyEvents events) {
  Pty *p = calloc(1, sizeof *p);
  *out = p;
  if (!p) return false;
  p->ev = events;
  InitOnceExecuteOnce(&api_once, load_apis, NULL, NULL);
  p->api = bundled ? &bundled_api : &system_api;
  InitializeCriticalSection(&p->qlock);
  InitializeConditionVariable(&p->qcv);
  if (!spawn(p, cmdline, folder, cols, rows)) goto fail;
  p->reader = CreateThread(NULL, 0, reader_main, p, 0, NULL);
  p->writer = CreateThread(NULL, 0, writer_main, p, 0, NULL);
  if (!p->reader || !p->writer) goto fail;
  if (!RegisterWaitForSingleObject(&p->exit_wait, p->proc, on_process_exit, p, INFINITE, WT_EXECUTEONLYONCE))
    goto fail;
  return true;
fail:
  pty_close(p);
  *out = NULL;
  return false;
}

void pty_resize(Pty *p, int cols, int rows) {
  if (!p || !p->pc) return;
  COORD size = { (SHORT)cols, (SHORT)rows };
  p->api->resize(p->pc, size);
}

bool pty_busy(Pty *p) {
  JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info;
  if (!p || !p->job) return false;
  if (!QueryInformationJobObject(p->job, JobObjectBasicAccountingInformation, &info, sizeof info, NULL)) return false;
  return info.ActiveProcesses > 1;
}

void pty_close(Pty *p) {
  if (!p) return;
  /* waits for a running exit callback, which still uses p */
  if (p->exit_wait && !UnregisterWaitEx(p->exit_wait, INVALID_HANDLE_VALUE))
    OutputDebugStringW(L"berth: UnregisterWaitEx failed\n");

  EnterCriticalSection(&p->qlock);
  p->qstop = true;
  WakeConditionVariable(&p->qcv);
  LeaveCriticalSection(&p->qlock);

  if (p->job) CloseHandle(p->job); /* kills the tree */
  else if (p->proc) TerminateProcess(p->proc, 1);
  /* The reader keeps draining while the pseudo console closes, then sees EOF. */
  if (p->pc) p->api->close(p->pc);
  if (p->reader) {
    while (WaitForSingleObject(p->reader, 50) == WAIT_TIMEOUT) CancelSynchronousIo(p->reader);
    CloseHandle(p->reader);
  }
  if (p->writer) {
    while (WaitForSingleObject(p->writer, 50) == WAIT_TIMEOUT) CancelSynchronousIo(p->writer);
    CloseHandle(p->writer);
  }
  if (p->in_w) CloseHandle(p->in_w);
  if (p->out_r) CloseHandle(p->out_r);
  if (p->proc) CloseHandle(p->proc);
  DeleteCriticalSection(&p->qlock);
  free(p->q);
  free(p);
}
