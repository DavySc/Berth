/* lb_main.c - lb.exe: the console, the environment and the question to Berth around lb.c.
 *
 * A console program, so that a shell, WSL included, waits for it and sees its exit code. It is
 * the only thing that opens the database: WAL does not work across the Windows and Linux file
 * systems, so an agent in WSL runs lb.exe and never the file.
 *
 * Thread: the main thread.  Locks: none.  Owns: nothing past the command. */
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#include <shellapi.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "envblock.h"
#include "lb.h"

#define ASK_MS 3000 /* how long berthctl may take to say who lives */
#define ASK_MAX 65536

static bool utf8(const wchar_t *w, char *out, size_t cap) {
  return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, -1, out, (int)cap, NULL, NULL) > 0;
}

/* The answer of `berthctl ls --json` for a session, run beside this program. */
static void ask_berth(void *ctx, const char *session, LbLive *out) {
  (void)ctx;
  memset(out, 0, sizeof *out);
  wchar_t exe[MAX_PATH];
  DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
  if (!n || n >= MAX_PATH) return;
  wchar_t *slash = wcsrchr(exe, L'\\');
  if (!slash) return;
  slash[1] = 0;
  wchar_t cmd[MAX_PATH + 160];
  wchar_t wsession[LB_SESSION_LEN + 1] = L"";
  if (session[0] && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, session, -1, wsession, LB_SESSION_LEN + 1) <= 0) return;
  /* the session is Berth's own name for it: letters, digits, - and _ (link_session_ok); refuse the rest here too */
  for (const wchar_t *c = wsession; *c; c++)
    if (!((*c >= L'0' && *c <= L'9') || (*c >= L'a' && *c <= L'z') || (*c >= L'A' && *c <= L'Z') || *c == L'-' || *c == L'_')) return;
  int k = _snwprintf_s(cmd, _countof(cmd), _TRUNCATE, L"\"%lsberthctl.exe\"%ls%ls ls --json", exe, wsession[0] ? L" --session " : L"", wsession);
  if (k < 0) return;

  SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
  HANDLE rd = NULL, wr = NULL;
  if (!CreatePipe(&rd, &wr, &sa, 0)) return;
  SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
  /* what berthctl complains about (control off, no host) is not for the agent that ran lb */
  HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
  STARTUPINFOW si = { .cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdOutput = wr,
                      .hStdError = nul != INVALID_HANDLE_VALUE ? nul : GetStdHandle(STD_ERROR_HANDLE), .hStdInput = INVALID_HANDLE_VALUE };
  PROCESS_INFORMATION pi = { 0 };
  BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
  CloseHandle(wr);
  if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
  if (!ok) {
    CloseHandle(rd);
    return; /* no berthctl beside us: unknown */
  }
  static char text[ASK_MAX];
  size_t have = 0;
  ULONGLONG until = GetTickCount64() + ASK_MS;
  for (;;) {
    DWORD avail = 0;
    if (!PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL)) break; /* the other end closed */
    if (avail) {
      DWORD got = 0;
      if (have + 1 >= sizeof text || !ReadFile(rd, text + have, (DWORD)(sizeof text - 1 - have), &got, NULL)) break;
      have += got;
      continue;
    }
    if (GetTickCount64() > until) {
      TerminateProcess(pi.hProcess, 1);
      have = 0;
      break;
    }
    Sleep(2);
  }
  DWORD code = 99;
  WaitForSingleObject(pi.hProcess, 1000);
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  CloseHandle(rd);
  text[have] = 0;
  if (code == 0) {
    LbLive l;
    if (have && lb_live_parse(text, &l)) *out = l; /* else: unknown */
  }
  /* Any other code is "unknown", so no claim is released: berthctl's 3 (no host found) also
   * comes from a window running with another elevation or account, where every pane lives. */
}

/* Bytes for the pane's terminal: written to the console itself, not to stdout, which an agent captures.
 * Virtual terminal processing is switched on for the write and put back after. */
static void emit_to_pane(void *ctx, const char *bytes, size_t n) {
  (void)ctx;
  HANDLE h = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
  if (h == INVALID_HANDLE_VALUE) return; /* no console: a hook with no terminal has nobody to tell */
  DWORD mode = 0, wrote = 0;
  bool changed = GetConsoleMode(h, &mode) && !(mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) &&
                 SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
  WriteFile(h, bytes, (DWORD)n, &wrote, NULL);
  if (changed) SetConsoleMode(h, mode);
  CloseHandle(h);
}

static void env_text(const wchar_t *name, char *out, size_t cap) {
  wchar_t w[512];
  DWORD n = GetEnvironmentVariableW(name, w, 512);
  out[0] = 0;
  if (n && n < 512 && !utf8(w, out, cap)) out[0] = 0;
}

static bool default_db(char *out, size_t cap) {
  wchar_t dir[MAX_PATH], file[MAX_PATH];
  DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
  if (!n || n >= MAX_PATH) return false;
  if (wcscat_s(dir, MAX_PATH, L"\\Berth") != 0) return false;
  CreateDirectoryW(dir, NULL);
  if (_snwprintf_s(file, MAX_PATH, _TRUNCATE, L"%ls\\logbook.db", dir) < 0) return false;
  return utf8(file, out, cap);
}

/* One argument as CreateProcess wants it: quoted when it has a space or a quote, backslashes doubled before a quote. */
static void quote(wchar_t *out, size_t cap, const wchar_t *s) {
  size_t k = 0;
  bool plain = *s && !wcspbrk(s, L" \t\"");
  if (plain) { wcsncpy_s(out, cap, s, _TRUNCATE); return; }
  if (k + 1 < cap) out[k++] = L'"';
  for (size_t i = 0;; i++) {
    size_t slashes = 0;
    while (s[i] == L'\\') { slashes++; i++; }
    if (!s[i]) {
      for (size_t j = 0; j < slashes * 2 && k + 1 < cap; j++) out[k++] = L'\\';
      break;
    }
    size_t n = s[i] == L'"' ? slashes * 2 + 1 : slashes;
    for (size_t j = 0; j < n && k + 1 < cap; j++) out[k++] = L'\\';
    if (k + 1 < cap) out[k++] = s[i];
  }
  if (k + 1 < cap) out[k++] = L'"';
  out[k] = 0;
}

/* The agent's program and command line, worked out before anything is claimed. The program is looked for on the
 * PATH only, never in the current directory (a cloned repo could hold a claude.exe or a cmd.exe of its own) and is
 * given to CreateProcess by its full path. A .cmd or .bat (npm installs agents that way) goes through the system's
 * cmd.exe /d /s /c; nothing of a task is in the words, so there is nothing to inject. */
typedef struct { wchar_t app[MAX_PATH], line[8192]; } Command;

static bool has_sep(const wchar_t *s) { return wcspbrk(s, L"\\/:") != NULL; }

static bool g_quiet; /* set while lb runs git or a hook for itself */
static bool build_command(const char *const *argv, int argc, Command *c) {
  static wchar_t rest[8192]; /* static: the stack frame would pass 16 KB (analyzer C6262); lb is one thread */
  wchar_t prog[1024], found[MAX_PATH];
  rest[0] = 0;
  if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, argv[0], -1, prog, 1024)) {
    fprintf(stderr, "lb: the agent's program is not valid text\n");
    return false;
  }
  for (int i = 1; i < argc; i++) {
    wchar_t w[1024], q[2200];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, argv[i], -1, w, 1024)) {
      fprintf(stderr, "lb: an argument of the agent is not valid text\n");
      return false;
    }
    quote(q, 2200, w);
    if (wcslen(rest) + wcslen(q) + 2 >= _countof(rest)) {
      fprintf(stderr, "lb: the agent's command line is too long\n");
      return false;
    }
    wcscat_s(rest, _countof(rest), L" ");
    wcscat_s(rest, _countof(rest), q);
  }
  static wchar_t path[32768];
  DWORD n = has_sep(prog) ? 0 : GetEnvironmentVariableW(L"PATH", path, _countof(path));
  bool ok = false;
  if (has_sep(prog)) {
    DWORD got = GetFullPathNameW(prog, MAX_PATH, found, NULL);
    ok = got && got < MAX_PATH && GetFileAttributesW(found) != INVALID_FILE_ATTRIBUTES;
  } else if (n && n < _countof(path)) {
    static const wchar_t *const ext[] = { L".exe", L".cmd", L".bat" };
    for (int i = 0; i < 3 && !ok; i++) {
      DWORD got = SearchPathW(path, prog, ext[i], MAX_PATH, found, NULL);
      ok = got && got < MAX_PATH;
    }
  }
  if (!ok && g_quiet) return false; /* git or a hook that is not there: the caller says what that means */
  if (!ok) {
    fprintf(stderr, "lb: %s is not on the PATH (for an agent, `lb agents` shows its command and agents.txt holds it)\n", argv[0]);
    return false;
  }
  size_t len = wcslen(found);
  bool script = len > 4 && (!_wcsicmp(found + len - 4, L".cmd") || !_wcsicmp(found + len - 4, L".bat"));
  wchar_t q[MAX_PATH + 4];
  if (script) {
    wchar_t sys[MAX_PATH];
    UINT got = GetSystemDirectoryW(sys, MAX_PATH);
    if (!got || got >= MAX_PATH - 12 || _snwprintf_s(c->app, MAX_PATH, _TRUNCATE, L"%ls\\cmd.exe", sys) < 0) return false;
    if (_snwprintf_s(c->line, _countof(c->line), _TRUNCATE, L"\"%ls\" /d /s /c \"\"%ls\"%ls\"", c->app, found, rest) < 0) goto long_line;
  } else {
    wcscpy_s(c->app, MAX_PATH, found);
    quote(q, _countof(q), found);
    if (_snwprintf_s(c->line, _countof(c->line), _TRUNCATE, L"%ls%ls", q, rest) < 0) goto long_line;
  }
  return true;
long_line:
  fprintf(stderr, "lb: the agent's command line is too long\n");
  return false;
}

static int prepare_agent(void *ctx, const char *const *argv, int argc) {
  (void)ctx;
  static Command c;
  return build_command(argv, argc, &c) ? 0 : -1;
}

static BOOL WINAPI keep_going(DWORD type) { return type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT; }

/* Runs the agent in this pane's console, and waits: the pane is where its work is watched. */
static int launch_agent(void *ctx, const char *const *argv, int argc) {
  (void)ctx;
  static Command c;
  if (!build_command(argv, argc, &c)) return -1;
  /* Ctrl+C belongs to the agent (it uses it to stop a turn). lb stays, so the pane keeps one owner and the exit code
   * is not lost. A handler, not "ignore": ignoring is inherited and the agent would stop hearing it. */
  SetConsoleCtrlHandler(keep_going, TRUE);
  STARTUPINFOW si = { .cb = sizeof si };
  PROCESS_INFORMATION pi;
  if (!CreateProcessW(c.app, c.line, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
    fprintf(stderr, "lb: could not start %s (error %lu). The task stays yours: lb release, or run it again\n", argv[0], (unsigned long)GetLastError());
    return -1;
  }
  CloseHandle(pi.hThread);
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  return code > 255 ? 255 : (int)code;
}

/* Runs gh or az for `lb import` and collects what it prints: stdout apart from stderr (az warns on stderr, and the
 * answer must stay JSON). It gets no window, no console input and 30 seconds. */
static void drain(HANDLE h, char *buf, size_t cap, size_t *n, bool keep_end) {
  DWORD avail = 0;
  while (h && PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL) && avail) {
    DWORD got = 0, want = avail;
    char scratch[4096];
    if (want > sizeof scratch) want = sizeof scratch;
    if (!ReadFile(h, scratch, want, &got, NULL) || !got) break;
    for (DWORD i = 0; i < got; i++) {
      if (*n + 1 >= cap) { /* full: what came first is dropped for a check (its end is what says why), what came last for the rest */
        if (!keep_end) break;
        size_t drop = *n > 4096 ? 4096 : *n;
        memmove(buf, buf + drop, *n - drop);
        *n -= drop;
      }
      buf[(*n)++] = scratch[i];
    }
  }
}

/* One program, run without a window, its output collected, a time limit, and a job so that what it starts goes with
 * it. merge: stderr joins stdout, in the order it came (a check's output); else they stay apart and, if it fails,
 * what it said on stderr is the answer. Returns its exit code, -1 if it could not be started. */
static int run_captured(const char *const *argv, int argc, char *out, size_t cap, ULONGLONG limit_ms, bool merge) {
  static Command c;
  if (!build_command(argv, argc, &c)) return -1;
  SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
  HANDLE out_r = NULL, out_w = NULL, err_r = NULL, err_w = NULL;
  if (!CreatePipe(&out_r, &out_w, &sa, 1 << 20)) return -1; /* a big pipe: a chatty check is not held up by our polling */
  if (merge) {
    DuplicateHandle(GetCurrentProcess(), out_w, GetCurrentProcess(), &err_w, 0, TRUE, DUPLICATE_SAME_ACCESS);
  } else if (!CreatePipe(&err_r, &err_w, &sa, 0)) {
    CloseHandle(out_r);
    CloseHandle(out_w);
    return -1;
  }
  SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
  if (err_r) SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);
  HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
  STARTUPINFOW si = { .cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdInput = nul, .hStdOutput = out_w, .hStdError = err_w };
  PROCESS_INFORMATION pi;
  HANDLE job = CreateJobObjectW(NULL, NULL);
  if (job) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim = { 0 };
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof lim);
  }
  BOOL ok = CreateProcessW(c.app, c.line, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, NULL, NULL, &si, &pi);
  if (ok) {
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
  }
  CloseHandle(out_w);
  CloseHandle(err_w);
  if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
  int code = -1;
  if (ok) {
    char errtext[2048];
    size_t nout = 0, nerr = 0;
    bool timed_out = false;
    ULONGLONG start = GetTickCount64();
    for (;;) {
      drain(out_r, out, cap, &nout, merge);
      if (err_r) drain(err_r, errtext, sizeof errtext, &nerr, false);
      if (WaitForSingleObject(pi.hProcess, 20) == WAIT_OBJECT_0) break;
      if (GetTickCount64() - start > limit_ms) {
        timed_out = true;
        if (job) TerminateJobObject(job, 1);
        else TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 2000);
        break;
      }
    }
    drain(out_r, out, cap, &nout, merge);
    if (err_r) drain(err_r, errtext, sizeof errtext, &nerr, false);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    code = exit_code > 0x7FFFFFFF ? 255 : (int)exit_code; /* a crash (0xC0000005) is a failure, not "could not start" */
    out[nout] = 0;
    char note[96] = "";
    if (timed_out) snprintf(note, sizeof note, "\n[no end in %llu seconds: stopped]", limit_ms / 1000);
    else if (exit_code > 0x7FFFFFFF) snprintf(note, sizeof note, "\n[the program crashed: exit code 0x%08lX]", (unsigned long)exit_code);
    if (note[0]) {
      size_t room = cap - 1 - strlen(note);
      if (nout > room) { /* keep the end, and the note after it */
        memmove(out, out + nout - room, room);
        nout = room;
      }
      snprintf(out + nout, cap - nout, "%s", note);
      if (!code) code = 1;
    }
    if (timed_out && !merge) { /* an answer that stopped halfway is no answer */
      snprintf(out, cap, "no answer in %llu seconds", limit_ms / 1000);
      nerr = 0;
    }
    if (!merge) {
      errtext[nerr] = 0;
      if (!code && nerr && !nout) code = 1; /* it said something and gave no answer */
      if (code && nerr) snprintf(out, cap, "%s", errtext); /* what it complained about */
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  } else {
    fprintf(stderr, "lb: could not start %s (error %lu)\n", argv[0], (unsigned long)GetLastError());
  }
  if (job) CloseHandle(job); /* anything of it still running ends here */
  CloseHandle(out_r);
  if (err_r) CloseHandle(err_r);
  return code;
}

static int fetch_remote(void *ctx, const char *const *argv, int argc, char *out, size_t cap) {
  (void)ctx;
  SetEnvironmentVariableW(L"GH_PROMPT_DISABLED", L"1"); /* ask nothing: nobody is there to answer */
  SetEnvironmentVariableW(L"NO_COLOR", L"1");
  return run_captured(argv, argc, out, cap, 30000, false);
}

/* What lb runs for itself (git for the facts, the person's hooks): nothing it says on stderr is kept, and a missing program is no message. */
static int run_quiet_here(void *ctx, const char *const *argv, int argc, char *out, size_t cap, unsigned timeout_s) {
  (void)ctx;
  g_quiet = true;
  int code = run_captured(argv, argc, out, cap, (ULONGLONG)timeout_s * 1000, false);
  g_quiet = false;
  return code;
}

/* `lb add --open`, `lb edit N --open`: the document in the person's editor ($VISUAL, $EDITOR, else Notepad), waited for. The
 * file is theirs for a moment in the temp folder and is deleted after. */
static int edit_doc_here(void *ctx, const char *start, char *out, size_t cap) {
  (void)ctx;
  wchar_t dir[MAX_PATH], path[MAX_PATH + 40];
  DWORD n = GetTempPathW(MAX_PATH, dir);
  if (!n || n >= MAX_PATH) return -1;
  _snwprintf_s(path, _countof(path), _TRUNCATE, L"%lsberth-task-%lu.md", dir, GetCurrentProcessId());
  HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  if (f == INVALID_HANDLE_VALUE) return -1;
  DWORD wrote = 0;
  BOOL ok = WriteFile(f, start, (DWORD)strlen(start), &wrote, NULL);
  CloseHandle(f);
  if (!ok) { DeleteFileW(path); return -1; }
  wchar_t editor[512] = L"";
  n = GetEnvironmentVariableW(L"VISUAL", editor, _countof(editor));
  if (!n || n >= _countof(editor)) n = GetEnvironmentVariableW(L"EDITOR", editor, _countof(editor));
  bool own_editor = n && n < _countof(editor);
  wchar_t sys[MAX_PATH], exe[MAX_PATH + 16], cmd[1500];
  n = GetSystemDirectoryW(sys, MAX_PATH);
  if (!n || n >= MAX_PATH) { DeleteFileW(path); return -1; }
  DWORD flags = 0;
  if (own_editor) {
    /* cmd.exe runs it, so `code --wait` (a .cmd) and `"C:\Program Files\...\editor.exe" -w` work as typed in the variable. A terminal editor
     * (vim, nano) needs a console you can see: when lb has none (the board started it), it gets one of its own. */
    _snwprintf_s(exe, _countof(exe), _TRUNCATE, L"%ls\\cmd.exe", sys);
    _snwprintf_s(cmd, _countof(cmd), _TRUNCATE, L"cmd.exe /d /s /c \"%ls \"%ls\"\"", editor, path);
    if (!GetConsoleWindow()) flags = CREATE_NEW_CONSOLE;
  } else { /* Notepad, directly: no console window for a GUI program */
    _snwprintf_s(exe, _countof(exe), _TRUNCATE, L"%ls\\notepad.exe", sys);
    _snwprintf_s(cmd, _countof(cmd), _TRUNCATE, L"notepad.exe \"%ls\"", path);
  }
  STARTUPINFOW si = { .cb = sizeof si };
  PROCESS_INFORMATION pi;
  int rc = -1;
  ULONGLONG began = GetTickCount64();
  if (CreateProcessW(exe, cmd, NULL, NULL, FALSE, flags, NULL, NULL, &si, &pi)) {
    CloseHandle(pi.hThread);
    if (WaitForSingleObject(pi.hProcess, 4 * 60 * 60 * 1000) == WAIT_OBJECT_0) rc = 0;
    CloseHandle(pi.hProcess);
  }
  if (rc == 0) {
    f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD got = 0, more = 0;
    char extra;
    if (f == INVALID_HANDLE_VALUE || !ReadFile(f, out, (DWORD)(cap - 1), &got, NULL)) rc = -1;
    else if (got == cap - 1 && ReadFile(f, &extra, 1, &more, NULL) && more) rc = -1; /* bigger than a task can be: not cut and then applied */
    else {
      out[got] = 0;
      if (got >= 3 && !memcmp(out, "\xEF\xBB\xBF", 3)) memmove(out, out + 3, got - 2); /* a BOM: Notepad's old way */
    }
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    /* an editor that hands the file to a window that is already open returns at once: what it printed is not what was written */
    if (rc == 0 && GetTickCount64() - began < 3000 && !strcmp(out, start)) rc = -2;
  }
  DeleteFileW(path);
  return rc;
}

/* The text of a rejected `--open` is kept in a file of its own, so that an hour in the editor is never lost. */
static int rescue_text(void *ctx, const char *text, char *path_out, size_t cap) {
  (void)ctx;
  wchar_t dir[MAX_PATH], wp[MAX_PATH + 48];
  DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
  if (n && n < MAX_PATH) _snwprintf_s(wp, _countof(wp), _TRUNCATE, L"%ls\\Berth\\rejected-task-%lu.md", dir, GetCurrentProcessId());
  else {
    n = GetTempPathW(MAX_PATH, dir);
    if (!n || n >= MAX_PATH) return -1;
    _snwprintf_s(wp, _countof(wp), _TRUNCATE, L"%lsberth-rejected-task-%lu.md", dir, GetCurrentProcessId());
  }
  HANDLE f = CreateFileW(wp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  if (f == INVALID_HANDLE_VALUE) return -1;
  DWORD wrote = 0;
  BOOL ok = WriteFile(f, text, (DWORD)strlen(text), &wrote, NULL);
  CloseHandle(f);
  if (!ok || !WideCharToMultiByte(CP_UTF8, 0, wp, -1, path_out, (int)cap, NULL, NULL)) return -1;
  return 0;
}

/* A check runs where lb was run, in the pane's folder, with the pane's environment. */
static int run_check_here(void *ctx, const char *const *argv, int argc, char *out, size_t cap, unsigned timeout_s) {
  (void)ctx;
  return run_captured(argv, argc, out, cap, (ULONGLONG)timeout_s * 1000, true);
}

int wmain(int argc, wchar_t **wargv) {
  static char store[64][8192];
  const char *argv[64];
  if (argc > 64) argc = 64;
  for (int i = 1; i < argc; i++) {
    if (!utf8(wargv[i], store[i], sizeof store[i])) {
      fprintf(stderr, "lb: argument %d is not valid text\n", i);
      return LB_USAGE;
    }
    argv[i - 1] = store[i];
  }
  SetConsoleOutputCP(CP_UTF8);
  setlocale(LC_ALL, ".UTF8"); /* the narrow CRT (fopen of a profile path with an accent) reads UTF-8 */
  (void)_setmode(_fileno(stdin), _O_BINARY); /* `lb add --from -`: a 0x1A byte is not the end of the text */
  (void)_setmode(_fileno(stdout), _O_BINARY); /* a line ends in \n, not \r\n: agents in WSL read it */
  (void)_setmode(_fileno(stderr), _O_BINARY);
  char db[1024];
  env_text(L"LB_DB", db, sizeof db);
  if (!db[0] && !default_db(db, sizeof db)) {
    fprintf(stderr, "lb: no place for the task log: set LB_DB or LOCALAPPDATA\n");
    return LB_FAILED;
  }
  char agents[1100];
  bool in_pane = GetEnvironmentVariableW(L"" ENV_HOST, NULL, 0) || GetEnvironmentVariableW(L"" ENV_PANE, NULL, 0); /* an agent must not point lb at a file of its own */
  if (!in_pane) env_text(L"LB_AGENTS", agents, sizeof agents);
  else agents[0] = 0;
  if (!agents[0]) { /* agents.txt beside the log */
    snprintf(agents, sizeof agents, "%s", db);
    char *cut = strrchr(agents, '\\');
    if (cut && (size_t)(cut - agents) + 12 < sizeof agents) strcpy(cut + 1, "agents.txt");
    else agents[0] = 0;
  }
  char checks[1100];
  if (!in_pane) env_text(L"LB_CHECKS", checks, sizeof checks);
  else checks[0] = 0;
  if (!checks[0]) { /* checks.txt beside the log */
    snprintf(checks, sizeof checks, "%s", db);
    char *cut = strrchr(checks, '\\');
    if (cut && (size_t)(cut - checks) + 12 < sizeof checks) strcpy(cut + 1, "checks.txt");
    else checks[0] = 0;
  }
  char hooks[1100];
  if (!in_pane) env_text(L"LB_HOOKS", hooks, sizeof hooks);
  else hooks[0] = 0;
  if (!hooks[0]) { /* hooks.txt beside the log */
    snprintf(hooks, sizeof hooks, "%s", db);
    char *cut = strrchr(hooks, '\\');
    if (cut && (size_t)(cut - hooks) + 12 < sizeof hooks) strcpy(cut + 1, "hooks.txt");
    else hooks[0] = 0;
  }
  LbEnv env = { .db = db, .live = ask_berth, .emit = emit_to_pane, .agents = agents[0] ? agents : NULL, .launch = launch_agent, .prepare = prepare_agent, .fetch = fetch_remote, .run_check = run_check_here, .run_quiet = run_quiet_here, .edit_doc = edit_doc_here, .rescue = rescue_text, .checks = checks[0] ? checks : NULL, .hooks = hooks[0] ? hooks : NULL };
  env_text(L"" ENV_HOST, env.who_host, sizeof env.who_host);
  env_text(L"" ENV_SESSION, env.who_session, sizeof env.who_session);
  char pane[16];
  env_text(L"" ENV_PANE, pane, sizeof pane);
  env.who_pane = atoi(pane);
  if (strlen(env.who_host) != LB_HOST_LEN) env.who_host[0] = 0; /* not a Berth pane's */
  return lb_run(argc - 1, argv, &env, stdout, stderr);
}
