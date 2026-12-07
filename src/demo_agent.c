/* demo_agent.c - a pretend coding agent that reports its state with OSC 7501,
 * so you can judge how berth should show it. "--text" prints a style sampler. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <conio.h>
#include <stdio.h>
#include <string.h>

static void put(const char *s) {
  DWORD n;
  WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)strlen(s), &n, NULL);
}

/* msg is sent base64 encoded, as the protocol requires. */
static void status(const char *state, const char *extra, const char *msg) {
  static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  char b64[256], out[400];
  size_t n = strlen(msg), o = 0;
  if (n > 180) n = 180;
  for (size_t i = 0; i < n; i += 3) {
    unsigned v = (unsigned char)msg[i] << 16;
    if (i + 1 < n) v |= (unsigned char)msg[i + 1] << 8;
    if (i + 2 < n) v |= (unsigned char)msg[i + 2];
    b64[o++] = abc[v >> 18];
    b64[o++] = abc[(v >> 12) & 63];
    b64[o++] = i + 1 < n ? abc[(v >> 6) & 63] : '=';
    b64[o++] = i + 2 < n ? abc[v & 63] : '=';
  }
  b64[o] = 0;
  snprintf(out, sizeof out, "\x1b]7501;state=%s%s:app=demo-agent:msg=%s\x1b\\", state, extra, b64);
  put(out);
}

static void sampler(void) {
  put("\x1b]0;style sampler\x07");
  put("\r\n  \x1b[1mbold\x1b[0m  \x1b[3mitalic\x1b[0m  \x1b[4munderline\x1b[0m  \x1b[4:2mdouble\x1b[0m"
      "  \x1b[9mstrike\x1b[0m  \x1b[2mfaint\x1b[0m  \x1b[7mreverse\x1b[0m\r\n\r\n  ");
  for (int i = 0; i < 16; i++) {
    char s[48];
    snprintf(s, sizeof s, "\x1b[48;5;%dm    \x1b[0m%s", i, i == 7 ? "\r\n  " : "");
    put(s);
  }
  put("\r\n\r\n  ");
  for (int i = 0; i < 8; i++) {
    char s[96];
    snprintf(s, sizeof s, "\x1b[3%dmansi%d \x1b[1m3%d \x1b[0m", i, i, i);
    put(s);
  }
  put("\r\n\r\n  ");
  for (int i = 0; i < 64; i++) {
    char s[48];
    snprintf(s, sizeof s, "\x1b[48;2;%d;%d;%dm ", i * 4, 80, 255 - i * 4);
    put(s);
  }
  put("\x1b[0m\r\n\r\n"
      "  ╭──────┬──────╮   ┏━━━┓  █▇▆▅▄▃▂▁ ░▒▓\r\n"
      "  │ box  │ draw │   ┃ x ┃  ▖▗▘▝▚▞\r\n"
      "  ╰──────┴──────╯   ┗━━━┛\r\n\r\n"
      "  Ambiguous glyphs: 0O 1lI| {}[]() -> => != <= >= :: ;; `'\"\r\n"
      "  Wide and symbols: 你好 テキスト \U0001F680 ✓ ✗ → é é\r\n"
      "  \x1b]8;;https://ghostty.org\x1b\\Middle-click this hyperlink\x1b]8;;\x1b\\\r\n\r\n"
      "  Press any key to close.\r\n");
  int key = _getch();
  (void)key;
}

static int ask(void) {
  put("\r\n\x1b[33m?\x1b[0m Allow \x1b[1mrm -rf build/\x1b[0m (pretend)  [y/n] ");
  status("blocked", ":kind=permission", "Allow running a command?");
  int c = _getch();
  put(c == 'y' ? "yes\r\n" : "no\r\n");
  return c;
}

static void run(void);

int main(int argc, char **argv) {
  SetConsoleOutputCP(CP_UTF8);
  DWORD mode = 0;
  HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
  if (GetConsoleMode(out, &mode))
    SetConsoleMode(out, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING | DISABLE_NEWLINE_AUTO_RETURN);
  if (argc > 1 && strcmp(argv[1], "--text") == 0) { sampler(); return 0; }

  do run(); while (_getch() == 'r');
  return 0;
}

static void run(void) {
  put("\x1b]0;demo agent\x07\x1b[1;36mdemo agent\x1b[0m  (nothing here touches your files)\r\n\r\n");
  static const char *steps[] = { "Reading the project", "Planning the change", "Editing layout.c", "Running tests" };
  for (int i = 0; i < 4; i++) {
    char extra[32], line[96];
    snprintf(extra, sizeof extra, ":progress=%d", i * 25);
    status("working", extra, steps[i]);
    snprintf(line, sizeof line, "\x1b[34m*\x1b[0m %s...\r\n", steps[i]);
    put(line);
    Sleep(1500);
  }
  int answer = ask();
  status("working", ":progress=90", "Wrapping up");
  Sleep(1500);
  if (answer == 'y') {
    status("done", "", "Finished: 3 files changed");
    put("\r\n\x1b[32mdone\x1b[0m  3 files changed\r\n");
  } else {
    status("error", "", "Stopped: permission denied");
    put("\r\n\x1b[31mstopped\x1b[0m  permission denied\r\n");
  }
  put("\r\nPress r to run again, any other key to close.\r\n");
}
