#include "pty.h"
#include "envblock.h"
#include "queue.h"
#include <stdio.h>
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
  Queue input;
};

/* A program that does not read for this long loses what does not fit. */
void pty_write(Pty *p, const void *data, size_t len) {
  if (p && len) queue_push(&p->input, NULL, 0, data, len);
}

static DWORD WINAPI writer_main(LPVOID arg) {
  Pty *p = arg;
  const uint8_t *batch;
  size_t len;
  while ((len = queue_take(&p->input, &batch, INFINITE)) != 0) {
    for (size_t off = 0; off < len;) {
      size_t left = len - off;
      DWORD chunk = left > 0x10000u ? 0x10000u : (DWORD)left, done = 0;
      if (!WriteFile(p->in_w, batch + off, chunk, &done, NULL) || !done) break;
      off += done;
    }
    queue_done(&p->input, len); /* what could not be written is gone with it */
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

static bool spawn(Pty *p, const wchar_t *cmdline, const wchar_t *folder, int cols, int rows, int pane,
                  const wchar_t *session, uint64_t host) {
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

  /* the host's own environment, and who this pane is */
  wchar_t pane_var[40], session_var[64], host_var[40];
  _snwprintf_s(pane_var, 40, _TRUNCATE, L"" ENV_PANE "=%d", pane);
  _snwprintf_s(session_var, 64, _TRUNCATE, L"" ENV_SESSION "=%ls", session);
  _snwprintf_s(host_var, 40, _TRUNCATE, L"" ENV_HOST "=%016llx", (unsigned long long)host);
  /* Berth's own folder first on PATH, so that lb and berthctl are found in every pane */
  wchar_t *path_var = NULL;
  size_t path_cap = 0;
  {
    wchar_t exe[MAX_PATH];
    DWORD en = GetModuleFileNameW(NULL, exe, MAX_PATH);
    wchar_t *slash = en && en < MAX_PATH ? wcsrchr(exe, L'\\') : NULL;
    DWORD pn = GetEnvironmentVariableW(L"PATH", NULL, 0);
    if (pn <= 1) pn = 0; /* unset, or set but empty: nothing to append to */
    if (slash) {
      if (slash == exe + 2 && exe[1] == L':') slash[1] = 0; /* "C:\" keeps its backslash: "C:" alone is the current folder of drive C */
      else *slash = 0;
      bool quote = wcschr(exe, L';') != NULL; /* a folder with ';' in it would split into two entries */
      path_cap = 8 + 2 + wcslen(exe) + 1 + pn + 1;
      path_var = malloc(path_cap * sizeof *path_var);
      if (path_var) {
        int k = _snwprintf_s(path_var, path_cap, _TRUNCATE, quote ? L"PATH=\"%ls\"" : L"PATH=%ls", exe);
        DWORD got = pn ? GetEnvironmentVariableW(L"PATH", path_var + k + 1, (DWORD)(path_cap - (size_t)k - 1)) : 0;
        if (k < 0 || (pn && (!got || got >= pn))) { free(path_var); path_var = NULL; }
        else if (got) path_var[k] = L';';
      }
    }
  }
  const uint16_t *extra[4] = { (const uint16_t *)pane_var, (const uint16_t *)session_var, (const uint16_t *)host_var,
                               (const uint16_t *)path_var };
  wchar_t *inherited = GetEnvironmentStringsW();
  if (!inherited) { free(path_var); goto cleanup; }
  size_t room = env_length((const uint16_t *)inherited) + 128 + path_cap;
  uint16_t *environment = malloc(room * sizeof *environment);
  size_t made = environment ? env_merge((const uint16_t *)inherited, extra, path_var ? 4 : 3, environment, room) : 0;
  FreeEnvironmentStringsW(inherited);
  free(path_var);
  if (!made) { free(environment); goto cleanup; }

  BOOL started = CreateProcessW(NULL, cmd, NULL, NULL, FALSE,
                                EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT,
                                environment, start, &si.StartupInfo, &pi);
  free(environment);
  if (!started) goto cleanup;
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
               int pane, const wchar_t *session, uint64_t host, PtyEvents events) {
  Pty *p = calloc(1, sizeof *p);
  *out = p;
  if (!p) return false;
  p->ev = events;
  InitOnceExecuteOnce(&api_once, load_apis, NULL, NULL);
  p->api = bundled ? &bundled_api : &system_api;
  queue_init(&p->input, INPUT_QUEUE_MAX);
  if (!spawn(p, cmdline, folder, cols, rows, pane, session, host)) goto fail;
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

void pty_terminate(Pty *p) {
  if (!p) return;
  if (p->job) TerminateJobObject(p->job, 1);
  else if (p->proc) TerminateProcess(p->proc, 1);
}

void pty_close(Pty *p) {
  if (!p) return;
  /* waits for a running exit callback, which still uses p */
  if (p->exit_wait && !UnregisterWaitEx(p->exit_wait, INVALID_HANDLE_VALUE))
    OutputDebugStringW(L"berth: UnregisterWaitEx failed\n");

  queue_stop(&p->input);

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
  queue_free(&p->input);
  free(p);
}
