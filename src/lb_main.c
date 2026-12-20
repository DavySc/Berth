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

/* Runs the agent in this pane's console, and waits: the pane is where its work is watched. A .cmd or .bat (npm
 * installs agents that way) goes through cmd.exe; nothing of a task is in the words, so there is nothing to inject. */
static int launch_agent(void *ctx, const char *const *argv, int argc) {
  (void)ctx;
  static wchar_t line[8192];
  line[0] = 0;
  for (int i = 0; i < argc; i++) {
    wchar_t w[1024], q[2200];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, argv[i], -1, w, 1024)) return -1;
    quote(q, 2200, w);
    if (i && wcscat_s(line, 8192, L" ")) return -1;
    if (wcscat_s(line, 8192, q)) return -1;
  }
  wchar_t prog[1024], found[MAX_PATH];
  MultiByteToWideChar(CP_UTF8, 0, argv[0], -1, prog, 1024);
  /* the program as it stands (an .exe), or a .cmd / .bat of that name on the PATH */
  static wchar_t full[8300];
  wchar_t *cmdline = line;
  if (!SearchPathW(NULL, prog, L".exe", MAX_PATH, found, NULL) &&
      (SearchPathW(NULL, prog, L".cmd", MAX_PATH, found, NULL) || SearchPathW(NULL, prog, L".bat", MAX_PATH, found, NULL))) {
    const wchar_t *args = line + (line[0] == L'"' ? (size_t)(wcschr(line + 1, L'"') - line) + 1 : wcscspn(line, L" "));
    if (_snwprintf_s(full, _countof(full), _TRUNCATE, L"cmd.exe /d /s /c \"\"%ls\"%ls\"", found, args) < 0) return -1;
    cmdline = full;
  }
  STARTUPINFOW si = { .cb = sizeof si };
  PROCESS_INFORMATION pi;
  if (!CreateProcessW(NULL, cmdline, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
    fprintf(stderr, "lb: could not start %s (error %lu). Is it on the PATH? `lb agents` shows the command\n", argv[0], (unsigned long)GetLastError());
    return -1;
  }
  CloseHandle(pi.hThread);
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  return code > 255 ? 255 : (int)code;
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
  _setmode(_fileno(stdout), _O_BINARY); /* a line ends in \n, not \r\n: agents in WSL read it */
  _setmode(_fileno(stderr), _O_BINARY);
  char db[1024];
  env_text(L"LB_DB", db, sizeof db);
  if (!db[0] && !default_db(db, sizeof db)) {
    fprintf(stderr, "lb: no place for the task log: set LB_DB or LOCALAPPDATA\n");
    return LB_FAILED;
  }
  char agents[1100];
  env_text(L"LB_AGENTS", agents, sizeof agents);
  if (!agents[0]) { /* agents.txt beside the log */
    snprintf(agents, sizeof agents, "%s", db);
    char *cut = strrchr(agents, '\\');
    if (cut && (size_t)(cut - agents) + 12 < sizeof agents) strcpy(cut + 1, "agents.txt");
    else agents[0] = 0;
  }
  LbEnv env = { .db = db, .live = ask_berth, .emit = emit_to_pane, .agents = agents[0] ? agents : NULL, .launch = launch_agent };
  env_text(L"" ENV_HOST, env.who_host, sizeof env.who_host);
  env_text(L"" ENV_SESSION, env.who_session, sizeof env.who_session);
  char pane[16];
  env_text(L"" ENV_PANE, pane, sizeof pane);
  env.who_pane = atoi(pane);
  if (strlen(env.who_host) != LB_HOST_LEN) env.who_host[0] = 0; /* not a Berth pane's */
  return lb_run(argc - 1, argv, &env, stdout, stderr);
}
