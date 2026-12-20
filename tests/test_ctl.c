/* test_ctl.c - berthctl without a pipe: arguments in, requests out, answers to text and exit codes. */
#include "../src/ctl.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

static char outbuf[1 << 20], errbuf[4096];
static size_t outn, errn;
static void sink_write(void *ctx, int fd, const char *s, size_t n) {
  (void)ctx;
  if (fd == 1) { memcpy(outbuf + outn, s, n); outn += n; outbuf[outn] = 0; }
  else { memcpy(errbuf + errn, s, n); errn += n; errbuf[errn] = 0; }
}
static const CtlSink sink = { NULL, sink_write };
static void clear(void) { outn = errn = 0; outbuf[0] = errbuf[0] = 0; }

static bool parse(CtlArgs *a, const char *line) {
  static char copy[1024];
  const char *argv[16];
  int argc = 0;
  snprintf(copy, sizeof copy, "%s", line);
  for (char *t = strtok(copy, " "); t && argc < 16; t = strtok(NULL, " ")) argv[argc++] = t;
  return ctl_parse(argc, argv, a);
}

static void test_parse(void) {
  static CtlArgs a;
  CHECK(parse(&a, "ls") && a.cmd == CMD_LS && !a.json && !a.session[0]);
  CHECK(parse(&a, "--session work ls --json") && a.json && !strcmp(a.session, "work"));
  CHECK(parse(&a, "ls --session 3") && !strcmp(a.session, "3"));
  CHECK(parse(&a, "capture 12 --scrollback --no-trim --rows 50") && a.cmd == CMD_CAPTURE && a.pane == 12 && a.scrollback &&
        a.no_trim && a.rows == 50);
  CHECK(parse(&a, "send 3 hello --enter") && a.cmd == CMD_SEND && a.pane == 3 && a.text_len == 6 && !memcmp(a.text, "hello\r", 6));
  CHECK(parse(&a, "send 3 a\\tb -e") && a.text_len == 3 && a.text[1] == '\t');
  CHECK(parse(&a, "send 3 a\\tb") && a.text_len == 4); /* literal without -e */
  CHECK(parse(&a, "send 3 -- -rf") && a.text_len == 3 && !memcmp(a.text, "-rf", 3));
  CHECK(parse(&a, "wait 4 --timeout 1500") && a.cmd == CMD_WAIT && a.timeout_ms == 1500);
  CHECK(parse(&a, "kill 9") && a.cmd == CMD_KILL && parse(&a, "paste 1") && a.cmd == CMD_PASTE && parse(&a, "events --json"));
  CHECK(parse(&a, "version") && a.cmd == CMD_VERSION);
  CHECK(parse(&a, "skill") && a.cmd == CMD_SKILL && parse(&a, "skill show") && a.cmd == CMD_SKILL && !parse(&a, "skill hide") && !parse(&a, "skill show more"));
  CHECK(parse(&a, "help") && a.cmd == CMD_HELP && a.help_for == CMD_COUNT);
  CHECK(parse(&a, "help send") && a.help_for == CMD_SEND);
  CHECK(parse(&a, "send --help") && a.cmd == CMD_HELP && a.help_for == CMD_SEND);
  CHECK(parse(&a, "--help") && a.cmd == CMD_HELP);

  /* what is refused, and says why */
  const char *const bad[] = {
    "", "frobnicate", "ls extra", "capture", "capture x", "capture 0", "capture 1000000000", "capture 1 2", "send 1",
    "send 1 a b", "send 1 \"\"", "send 1 a\\q -e", "send 1 a\\x4 -e", "send 1 a\\ -e", "ls --scrollback", "send 1 a --json",
    "kill 1 --enter", "wait 1 --timeout", "wait 1 --timeout abc", "wait 1 --timeout 99999999", "capture 1 --rows -1",
    "--session", "--session a/b ls", "--session ls", "ls --bogus", "help nothing", "help a b", "paste", "wait",
  };
  for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
    bool ok = parse(&a, bad[i]);
    /* "send 1 \"\"" is two characters here, not an empty string: skip what the splitter cannot say */
    if (!strcmp(bad[i], "send 1 \"\"")) continue;
    CHECK(!ok && a.error[0]);
  }
  CHECK(parse(&a, "--session 12345678901234567890123456789012 ls"));  /* 32 characters */
  CHECK(!parse(&a, "--session 123456789012345678901234567890123 ls")); /* 33 */
  const char *empty[] = { "send", "1", "" };
  CHECK(!ctl_parse(3, empty, &a)); /* nothing to send */
  const char *enter[] = { "send", "1", "", "--enter" };
  CHECK(ctl_parse(4, enter, &a) && a.text_len == 1 && a.text[0] == '\r');
}

static void test_help(void) {
  for (int c = 0; c < CMD_COUNT; c++) {
    clear();
    ctl_help((CtlCmd)c, &sink);
    CHECK(strlen(ctl_name((CtlCmd)c)) > 0 && strstr(outbuf, ctl_name((CtlCmd)c)) && strstr(outbuf, "usage: berthctl") && outn > 40);
  }
  clear();
  ctl_help(CMD_COUNT, &sink);
  for (int c = 0; c < CMD_COUNT; c++) CHECK(strstr(outbuf, ctl_name((CtlCmd)c)));
  CHECK(strstr(outbuf, "exit codes"));
  static CtlArgs a;
  clear();
  parse(&a, "version");
  CHECK(ctl_local(&a, &sink) == 0 && strstr(outbuf, "43540002"));
  /* the guide is made from the table: nothing can be in the table and missing from it */
  clear();
  ctl_guide(&sink);
  for (int c = 0; c < CMD_COUNT; c++)
    if (c != CMD_HELP) { char want[64]; snprintf(want, sizeof want, "`berthctl %s", ctl_name((CtlCmd)c)); CHECK(strstr(outbuf, want)); }
  CHECK(strstr(outbuf, "BERTH_PANE") && strstr(outbuf, "BERTH_SESSION") && strstr(outbuf, "Exit codes") && strstr(outbuf, "124"));
  CHECK(strstr(outbuf, "`ls --json`")); /* only the JSON listing carries the revision */
  clear();
  parse(&a, "skill show");
  CHECK(ctl_local(&a, &sink) == 0 && strstr(outbuf, "# Driving Berth") && !errn);
  CHECK(!ctl_needs_host(CMD_SKILL));
  CHECK(ctl_needs_host(CMD_LS) && !ctl_needs_host(CMD_HELP) && !ctl_needs_host(CMD_VERSION) && ctl_reads_input(CMD_PASTE) && !ctl_reads_input(CMD_SEND));
}

static void test_escapes(void) {
  uint8_t out[16];
  size_t n = 0;
  CHECK(ctl_unescape("a\\nb\\r\\t\\e\\\\\\x41\\xfF", out, sizeof out, &n) && n == 9 && !memcmp(out, "a\nb\r\t\x1b\\A\xff", 9));
  CHECK(ctl_unescape("", out, sizeof out, &n) && n == 0);
  CHECK(!ctl_unescape("\\", out, sizeof out, &n) && !ctl_unescape("\\x", out, sizeof out, &n) && !ctl_unescape("\\xg0", out, sizeof out, &n));
  CHECK(!ctl_unescape("abcd", out, 3, &n) && ctl_unescape("abc", out, 3, &n));

  char j[64];
  CHECK(ctl_json_string("a\"b\\c\n\t\x01\x7f", 9, j, sizeof j) && !strcmp(j, "\"a\\\"b\\\\c\\n\\t\\u0001\\u007f\""));
  CHECK(ctl_json_string("\xC2\x9B[31m", 6, j, sizeof j) && !strcmp(j, "\"\\u009b[31m\"")); /* a C1 CSI */
  CHECK(ctl_json_string("\xE4\xB8\xAD", 3, j, sizeof j) && !strcmp(j, "\"\xE4\xB8\xAD\""));
  CHECK(ctl_json_string("", 0, j, sizeof j) && !strcmp(j, "\"\""));
  CHECK(ctl_json_string("abc", 3, j, 6) && !ctl_json_string("abc", 3, j, 5) && !ctl_json_string("abc", 3, j, 2));
}

static WireMsg msg(uint8_t type) { return (WireMsg){ .type = type, .tag = CTL_TAG }; }

static void test_requests(void) {
  static CtlArgs a;
  WireMsg m;
  const uint8_t *data;
  size_t len;
  parse(&a, "ls");
  CHECK(ctl_request(&a, NULL, 0, &m, &data, &len) && m.type == MSG_CTL_LIST && m.tag == CTL_TAG && !len);
  parse(&a, "capture 7 --scrollback --rows 9");
  CHECK(ctl_request(&a, NULL, 0, &m, &data, &len) && m.type == MSG_CTL_CAPTURE && m.id == 7 && m.kind == CTLCAP_TEXT &&
        m.flags == (CTLCAPF_TRIM | CTLCAPF_SCROLLBACK) && m.arg == 9);
  parse(&a, "capture 7 --no-trim");
  CHECK(ctl_request(&a, NULL, 0, &m, &data, &len) && m.flags == 0);
  parse(&a, "send 2 hi");
  CHECK(ctl_request(&a, NULL, 0, &m, &data, &len) && m.type == MSG_CTL_SEND && m.id == 2 && len == 2 && !memcmp(data, "hi", 2));
  parse(&a, "paste 2");
  CHECK(!ctl_request(&a, NULL, 0, &m, &data, &len)); /* nothing to paste */
  CHECK(ctl_request(&a, (const uint8_t *)"x\ny", 3, &m, &data, &len) && m.type == MSG_CTL_PASTE && len == 3);
  parse(&a, "wait 2 --timeout 5");
  CHECK(ctl_request(&a, NULL, 0, &m, &data, &len) && m.type == MSG_CTL_WAIT && m.arg == 5);
  parse(&a, "kill 2");
  CHECK(ctl_request(&a, NULL, 0, &m, &data, &len) && m.type == MSG_CTL_KILL && m.id == 2);
  parse(&a, "events");
  CHECK(ctl_request(&a, NULL, 0, &m, &data, &len) && m.type == MSG_CTL_WATCH && m.arg == (1u << CTLEV_COUNT) - 1);
  parse(&a, "help");
  CHECK(!ctl_request(&a, NULL, 0, &m, &data, &len));
  /* every request it can make is one the wire layer accepts */
  static uint8_t buf[WIRE_MAX_PAYLOAD_FIXED + 70000];
  const char *const all[] = { "ls", "capture 1", "capture 1 --scrollback --rows 5 --no-trim", "send 1 x", "wait 1", "wait 1 --timeout 7", "kill 1", "events" };
  for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
    WireMsg out;
    parse(&a, all[i]);
    ctl_request(&a, NULL, 0, &m, &data, &len);
    size_t n = wire_fixed(&m, buf);
    if (len) memcpy(buf + n, data, len);
    CHECK(wire_parse(m.type, buf, n + len, &out));
  }
}

static void run(CtlRun *r, const CtlArgs *a) { clear(); ctl_run_start(r, a); }

static void test_answers(void) {
  static CtlArgs a;
  static CtlRun r;
  WireMsg m;

  /* ls */
  static CtlPane panes[2];
  static uint8_t put[WIRE_MAX_CTL_LIST];
  panes[0] = (CtlPane){ .id = 1, .cols = 80, .rows = 24, .busy = true, .status = ST_WORKING };
  strcpy(panes[0].title, "pwsh \x1b[31m\"x\"");
  panes[1] = (CtlPane){ .id = 2, .cols = 120, .rows = 40, .exited = true, .exit_code = 3 };
  strcpy(panes[1].title, "\xE4\xB8\xAD");
  size_t n = wire_ctl_panes_put(panes, 2, put);
  m = msg(MSG_CTL_LISTED);
  m.revision = 17;
  m.host = 0xA1B2C3D4E5F60718ull;
  m.data = put;
  m.len = n;
  parse(&a, "ls");
  run(&r, &a);
  CHECK(ctl_reply(&r, &m, &sink) == CTL_DONE && r.exit_code == 0);
  CHECK(strstr(outbuf, "pwsh ?[31m\"x\"") && strstr(outbuf, "exited 3") && strstr(outbuf, "busy") && strstr(outbuf, "working") &&
        strstr(outbuf, "80x24") && !strchr(outbuf, 0x1b) && strstr(outbuf, "\xE4\xB8\xAD"));
  parse(&a, "ls --json");
  run(&r, &a);
  CHECK(ctl_reply(&r, &m, &sink) == CTL_DONE);
  CHECK(strstr(outbuf, "{\"host\":\"a1b2c3d4e5f60718\",\"revision\":17,\"panes\":[{\"id\":1,") && strstr(outbuf, "\"title\":\"pwsh \\u001b[31m\\\"x\\\"\"") &&
        strstr(outbuf, "\"exited\":true,\"exit_code\":3") && strstr(outbuf, "\"status\":\"working\"") && outbuf[outn - 1] == '\n' &&
        !strchr(outbuf, 0x1b));
  /* a list that is not one */
  m.len = 1;
  run(&r, &a);
  CHECK(ctl_reply(&r, &m, &sink) == CTL_DONE && r.exit_code == 1 && errn > 0);

  /* capture in pieces */
  parse(&a, "capture 1");
  run(&r, &a);
  m = msg(MSG_CTL_DATA);
  m.data = (const uint8_t *)"hello\n";
  m.len = 6;
  CHECK(ctl_reply(&r, &m, &sink) == CTL_MORE);
  m.data = (const uint8_t *)"world\n";
  CHECK(ctl_reply(&r, &m, &sink) == CTL_MORE);
  m = msg(MSG_CTL_DATA_END);
  m.arg = 12;
  CHECK(ctl_reply(&r, &m, &sink) == CTL_DONE && r.exit_code == 0 && !strcmp(outbuf, "hello\nworld\n"));
  run(&r, &a);
  m.arg = 5;
  CHECK(ctl_reply(&r, &m, &sink) == CTL_DONE && r.exit_code == 1 && errn > 0); /* it came out the wrong length */

  /* results and what they exit with */
  struct { uint8_t status; int code; } results[] = {
    { CTL_OK, 0 }, { CTL_NO_PANE, 1 }, { CTL_TOO_BIG, 1 }, { CTL_BUSY, 1 }, { CTL_REFUSED, 4 }, { CTL_LIMIT, 1 }, { CTL_BAD, 1 }, { CTL_UNSUPPORTED, 5 },
  };
  const char *const verbs[] = { "send 1 x", "paste 1", "kill 1", "capture 1", "wait 1" };
  for (size_t v = 0; v < sizeof verbs / sizeof verbs[0]; v++) {
    parse(&a, verbs[v]);
    for (size_t i = 0; i < sizeof results / sizeof results[0]; i++) {
      run(&r, &a);
      m = msg(MSG_CTL_RESULT);
      m.kind = results[i].status;
      CHECK(ctl_reply(&r, &m, &sink) == CTL_DONE && r.exit_code == results[i].code);
      CHECK((results[i].status == CTL_OK) == (errn == 0));
    }
  }
  CHECK(strlen(ctl_status_text(CTL_NO_PANE)) > 3 && strstr(ctl_status_text(CTL_TOO_BIG), "--rows") && !strcmp(ctl_status_text(99), "unknown answer"));

  /* answers that are not ours are skipped */
  parse(&a, "kill 1");
  run(&r, &a);
  m = msg(MSG_CTL_RESULT);
  m.tag = 99;
  CHECK(ctl_reply(&r, &m, &sink) == CTL_MORE);
  m = msg(MSG_WELCOME);
  CHECK(ctl_reply(&r, &m, &sink) == CTL_MORE);
  m = msg(MSG_CTL_EVENT);
  m.revision = 1;
  CHECK(ctl_reply(&r, &m, &sink) == CTL_MORE && outn == 0);

  /* wait */
  parse(&a, "wait 1");
  m = msg(MSG_CTL_WAITED);
  m.kind = CTLWAIT_EXITED;
  m.value = 42;
  run(&r, &a);
  CHECK(ctl_reply(&r, &m, &sink) == CTL_DONE && r.exit_code == 42 && !strcmp(outbuf, "exited 42\n"));
  m.value = 0xC000013Au;
  run(&r, &a);
  CHECK(ctl_reply(&r, &m, &sink) == CTL_DONE && r.exit_code == (int)0xC000013Au);
  m.kind = CTLWAIT_TIMEOUT;
  m.value = 0;
  run(&r, &a);
  CHECK(ctl_reply(&r, &m, &sink) == CTL_DONE && r.exit_code == 124 && !strcmp(outbuf, "timeout\n"));
  m.kind = CTLWAIT_GONE;
  run(&r, &a);
  CHECK(ctl_reply(&r, &m, &sink) == CTL_DONE && r.exit_code == 125 && !strcmp(outbuf, "gone\n"));
  parse(&a, "wait 1 --json");
  m.kind = CTLWAIT_EXITED;
  m.value = 3;
  run(&r, &a);
  CHECK(ctl_reply(&r, &m, &sink) == CTL_DONE && !strcmp(outbuf, "{\"outcome\":\"exited\",\"code\":3}\n"));

  /* events: the watch is accepted, then lines until the end */
  parse(&a, "events");
  run(&r, &a);
  m = msg(MSG_CTL_EVENT);
  m.revision = 5;
  m.kind = CTLEV_ADDED;
  m.id = 2;
  CHECK(ctl_reply(&r, &m, &sink) == CTL_MORE && outn == 0); /* before the watch is confirmed: not ours yet */
  m = msg(MSG_CTL_RESULT);
  m.kind = CTL_OK;
  CHECK(ctl_reply(&r, &m, &sink) == CTL_MORE && r.watching);
  m = msg(MSG_CTL_EVENT);
  m.revision = 6;
  m.kind = CTLEV_EXITED;
  m.id = 2;
  m.value = 9;
  CHECK(ctl_reply(&r, &m, &sink) == CTL_MORE && !strcmp(outbuf, "6 exited pane 2 code 9\n"));
  m.revision = 7;
  m.kind = CTLEV_TITLE;
  CHECK(ctl_reply(&r, &m, &sink) == CTL_MORE && strstr(outbuf, "7 title pane 2\n"));
  CHECK(ctl_lost(&r, &sink) == 0 && errn == 0); /* the host going ends the stream well */
  parse(&a, "events --json");
  run(&r, &a);
  m = msg(MSG_CTL_RESULT);
  CHECK(ctl_reply(&r, &m, &sink) == CTL_MORE);
  m = msg(MSG_CTL_EVENT);
  m.revision = 8;
  m.kind = CTLEV_REMOVED;
  m.id = 4;
  ctl_reply(&r, &m, &sink);
  CHECK(!strcmp(outbuf, "{\"revision\":8,\"kind\":\"removed\",\"pane\":4,\"value\":0}\n"));
  parse(&a, "events");
  run(&r, &a);
  m = msg(MSG_CTL_RESULT);
  m.kind = CTL_REFUSED;
  CHECK(ctl_reply(&r, &m, &sink) == CTL_DONE && r.exit_code == 4); /* the watch itself was refused */

  /* the connection ended */
  parse(&a, "kill 1");
  run(&r, &a);
  CHECK(ctl_lost(&r, &sink) == 1 && errn > 0);

  CHECK(ctl_welcome_exit(WELCOME_OK) == 0 && ctl_welcome_exit(WELCOME_REFUSED) == 4 && ctl_welcome_exit(WELCOME_FULL) == 4 &&
        ctl_welcome_exit(WELCOME_WRONG_VERSION) == 4 && ctl_welcome_exit(WELCOME_TAKEN) == 1);
}

/* whatever the arguments are, parsing neither crashes nor leaves a half-built command */
static void test_random(void) {
  static const char *const words[] = { "ls", "capture", "send", "paste", "wait", "kill", "events", "help", "version", "--json", "--session",
                                       "--rows", "--timeout", "--enter", "-e", "--", "-", "1", "999999999", "0", "x\\", "\\x4", "", "--help" };
  static CtlArgs a;
  uint64_t rng = 88172645463325252ull;
  for (int i = 0; i < 20000; i++) {
    const char *argv[8];
    int argc = (int)(rng % 8);
    for (int k = 0; k < argc; k++) {
      rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
      argv[k] = words[rng % (sizeof words / sizeof words[0])];
    }
    rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
    if (ctl_parse(argc, argv, &a)) {
      CHECK(a.cmd < CMD_COUNT);
      CHECK(a.cmd != CMD_SEND || (a.text_len >= 1 && a.text_len < CTL_TEXT_MAX));
    } else {
      CHECK(a.error[0] != 0);
    }
  }
}

int main(void) {
  test_parse();
  test_help();
  test_escapes();
  test_requests();
  test_answers();
  test_random();
  printf("%d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
