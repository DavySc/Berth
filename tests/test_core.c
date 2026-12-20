/* test_core.c - unit tests for the parts with no Windows in them. */
#include "../src/focushist.h"
#include "../src/queue.h"
#include "../src/envblock.h"
#include "../src/layout.h"
#include "../src/settings.h"
#include "../src/status.h"
#include "../src/text.h"
#include "../src/theme.h"
#include "../src/undoclose.h"
#include "../src/wire.h"
#include "../src/workspace.h"
#include <stdio.h>
#include <string.h>

static int checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

static StatusStr str(const char *s) { return (StatusStr){ s, strlen(s) }; }

static void report(StatusSet *s, const char *id, StatusState st) {
  StatusReport r = { .state = st, .progress = -1, .id = str(id) };
  status_apply(s, &r);
}

/* ASCII to cells */
static int cells_of(const char *s, uint32_t *out) {
  int n = 0;
  for (; s[n]; n++) out[n] = (unsigned char)s[n];
  return n;
}

/* The address covering the first character of `mark`, compared with `want`. */
static bool url_is(const char *line, const char *mark, const char *want) {
  uint32_t cells[256];
  int n = cells_of(line, cells), a = 0, b = 0;
  const char *m = strstr(line, mark);
  if (!m || !text_url_at(cells, n, (int)(m - line), &a, &b)) return want == NULL;
  return want && (size_t)(b - a) == strlen(want) && !memcmp(line + a, want, strlen(want));
}

static bool folder_is(const char *report, const char *want) {
  char out[260];
  bool ok = text_folder(report, strlen(report), "mypc", out, sizeof out);
  return want ? ok && !strcmp(out, want) : !ok;
}

static void test_text(void) {
  CHECK(url_is("see https://example.com/a?b=1#c now", "example", "https://example.com/a?b=1#c"));
  CHECK(url_is("see https://example.com now", "see", NULL));
  CHECK(url_is("see https://example.com now", "now", NULL));
  CHECK(url_is("(http://x.org/wiki/A_(b)).", "wiki", "http://x.org/wiki/A_(b)"));
  CHECK(url_is("[docs](https://x.org/y), then", "x.org", "https://x.org/y"));
  CHECK(url_is("<http://a.b/c>", "a.b", "http://a.b/c"));
  CHECK(url_is("'HTTPS://A.B/C'", "A.B", "HTTPS://A.B/C"));
  CHECK(url_is("a http://one.nl b http://two.nl", "two", "http://two.nl"));
  CHECK(url_is("http://r.com/?to=http://s.com", "s.com", "http://r.com/?to=http://s.com"));
  CHECK(url_is("http:// nothing", "nothing", NULL));
  CHECK(url_is("http://", "http", NULL));
  CHECK(url_is("file:///c:/x ftp://h", "c:", NULL));
  uint32_t cells[64];
  int n = cells_of("|http://box.nl|", cells), a = 0, b = 0;
  cells[0] = cells[n - 1] = 0x2502; /* a TUI's border */
  CHECK(text_url_at(cells, n, 5, &a, &b) && a == 1 && b == n - 1);

  n = cells_of("ab.cd  ef_g", cells);
  CHECK(text_word(cells, n, 0, WORD_NEXT) == 2);
  CHECK(text_word(cells, n, 2, WORD_NEXT) == 3);
  CHECK(text_word(cells, n, 3, WORD_NEXT) == 7);
  CHECK(text_word(cells, n, 7, WORD_NEXT) == -1);
  CHECK(text_word(cells, n, -1, WORD_NEXT) == 0);
  CHECK(text_word(cells, n, 7, WORD_PREV) == 3);
  CHECK(text_word(cells, n, 0, WORD_PREV) == -1);
  CHECK(text_word(cells, n, n, WORD_PREV) == 7);
  CHECK(text_word(cells, n, 0, WORD_END) == 1);
  CHECK(text_word(cells, n, 4, WORD_END) == 10);
  CHECK(text_word(cells, n, 10, WORD_END) == -1);

  CHECK(folder_is("C:\\Users\\me", "C:\\Users\\me"));
  CHECK(folder_is("\"d:/work tree\"", "d:\\work tree"));
  CHECK(folder_is("C:", "C:\\"));
  CHECK(folder_is("file:///C:/a%20b/%C3%A9", "C:\\a b\\\xC3\xA9"));
  CHECK(folder_is("file://localhost/C:/x", "C:\\x"));
  CHECK(folder_is("FILE://MyPC/C:/x", "C:\\x"));
  CHECK(folder_is("file://evil/C:/x", NULL));
  CHECK(folder_is("\\\\evil\\share", NULL));
  CHECK(folder_is("//evil/share", NULL));
  CHECK(folder_is("file:////evil/share", NULL));
  CHECK(folder_is("file:///%5C%5Cevil/share", NULL));
  CHECK(folder_is("\\\\?\\C:\\x", NULL));
  CHECK(folder_is("/home/me", NULL));
  CHECK(folder_is("file://mypc/home/me", NULL));
  CHECK(folder_is("relative\\path", NULL));
  CHECK(folder_is("C:relative", NULL));
  CHECK(folder_is("C:\\x:stream", NULL));
  CHECK(folder_is("C:\\a\nb", NULL));
  CHECK(folder_is("file:///C:/a%00b", NULL));
  CHECK(folder_is("file:///C:/a%2", NULL));
  CHECK(folder_is("", NULL));
  char small[8];
  CHECK(!text_folder("C:\\much\\too\\long", 16, "", small, sizeof small));
  CHECK(text_folder("C:\\abcd", 7, "", small, sizeof small));
}

static void test_status(void) {
  static StatusSet s;
  CHECK(status_top(&s) == NULL);
  report(&s, "", ST_WORKING);
  report(&s, "a", ST_BLOCKED);
  report(&s, "a/b", ST_DONE);
  report(&s, "ab", ST_IDLE);
  CHECK(s.count == 4);
  CHECK(status_top(&s)->state == ST_BLOCKED);
  CHECK(s.unseen);
  report(&s, "a", ST_NONE); /* clears a and a/b, not ab */
  CHECK(s.count == 2);
  CHECK(!s.unseen);
  report(&s, "", ST_NONE);
  CHECK(s.count == 0);

  report(&s, "", ST_WORKING);
  report(&s, "x", ST_ERROR);
  status_end_of_program(&s);
  CHECK(s.count == 1 && s.rec[0].state == ST_ERROR);
  status_seen(&s);
  CHECK(!s.unseen);

  char big[400];
  memset(big, 'x', sizeof big);
  StatusReport r = { .state = ST_WORKING, .progress = 250, .id = { big, sizeof big } };
  status_apply(&s, &r);
  CHECK(s.count == 1); /* an over-long id is ignored, never rerouted */
  r.id = str("p");
  r.msg = (StatusStr){ big, sizeof big };
  status_apply(&s, &r);
  CHECK(s.count == 2 && s.rec[1].progress == -1);
  CHECK(strlen(s.rec[1].msg) == sizeof s.rec[1].msg - 1);

  for (int i = 0; i < 100; i++) {
    char id[16];
    snprintf(id, sizeof id, "n%d", i);
    report(&s, id, ST_IDLE);
  }
  CHECK(s.count == STATUS_MAX_RECORDS);

  /* truncation never splits a UTF-8 character */
  static StatusSet u;
  char app[70];
  memset(app, 'a', 62);
  memcpy(app + 62, "\xC3\xA9", 3);
  StatusReport ru = { .state = ST_IDLE, .app = str(app) };
  status_apply(&u, &ru);
  CHECK(strlen(u.rec[0].app) == 62);
}

static void test_layout(void) {
  Layout l;
  int ids[LAYOUT_MAX_PANES];
  Box area = { 0, 0, 1001, 601 };
  layout_init(&l, 1);
  CHECK(layout_split(&l, 1, 2, true));
  CHECK(layout_split(&l, 2, 3, false));
  CHECK(!layout_split(&l, 99, 4, true));
  layout_arrange(&l, area, 1);
  CHECK(layout_count(&l) == 3);
  CHECK(layout_box(&l, 1).w == 500 && layout_box(&l, 2).x == 501);
  CHECK(layout_box(&l, 2).h == 300 && layout_box(&l, 3).y == 301);
  CHECK(layout_neighbor(&l, 1, DIR_RIGHT) != 0);
  CHECK(layout_neighbor(&l, 2, DIR_LEFT) == 1);
  CHECK(layout_neighbor(&l, 2, DIR_DOWN) == 3);
  CHECK(layout_neighbor(&l, 1, DIR_LEFT) == 0);
  CHECK(layout_resize(&l, 1, DIR_RIGHT, 0.1f));
  layout_arrange(&l, area, 1);
  CHECK(layout_box(&l, 1).w == 600);
  for (int i = 0; i < 50; i++) layout_resize(&l, 1, DIR_RIGHT, 0.1f);
  layout_arrange(&l, area, 1);
  CHECK(layout_box(&l, 1).w == 900); /* clamped */
  int node = layout_divider_at(&l, 900, 100, 3);
  CHECK(node >= 0);
  layout_drag_divider(&l, node, -5000, 0);
  layout_arrange(&l, area, 1);
  CHECK(layout_box(&l, 1).w == 100);
  CHECK(layout_remove(&l, 2) == 3);
  CHECK(layout_panes(&l, ids, LAYOUT_MAX_PANES) == 2 && ids[0] == 1 && ids[1] == 3);
  CHECK(layout_remove(&l, 1) == 3);
  CHECK(layout_remove(&l, 3) == 0);
  CHECK(layout_count(&l) == 0);

  layout_init(&l, 1);
  for (int i = 2; i <= LAYOUT_MAX_PANES; i++) CHECK(layout_split(&l, i - 1, i, i % 2 != 0));
  CHECK(!layout_split(&l, 1, 100, true));
  layout_arrange(&l, (Box){ 0, 0, 3, 3 }, 10); /* smaller than the gaps */
  for (int i = LAYOUT_MAX_PANES; i > 1; i--) CHECK(layout_remove(&l, i) != 0);
  CHECK(layout_count(&l) == 1);
}

static void test_settings(void) {
  Settings a, b;
  static char text[16384];
  settings_defaults(&a);
  for (int i = 0; i < settings_count(); i++) {
    const SettingDef *d = settings_def(i);
    CHECK(d->choices ? d->def >= 0 && d->def < d->nchoices : d->def >= d->min && d->def <= d->max);
    settings_step(&a, i, 1);
  }
  size_t n = settings_format(&a, text, sizeof text);
  CHECK(n > 0);
  settings_defaults(&b);
  CHECK(settings_parse(&b, text, n) == 0);
  CHECK(memcmp(&a, &b, sizeof a) == 0); /* save then load is lossless */
  CHECK(settings_format(&a, text, 40) == 0);

  settings_defaults(&b);
  const char *messy = "\xEF\xBB\xBF  font_size=99999999999999\r\n# c\n\nfont_size = 900\nnope = 1\ntheme\n"
                      "theme = nord\ncursor_style = sideways\npadding = -3\n=\n";
  CHECK(settings_parse(&b, messy, strlen(messy)) == 5);
  CHECK(b.font_size == 32);
  CHECK(b.padding == 0);
  CHECK(strcmp(theme_get(b.theme)->name, "nord") == 0);
  CHECK(b.cursor_style == CUR_BLOCK);

  for (int p = 0; p < settings_preset_count(); p++) {
    Settings s;
    settings_defaults(&s);
    s.font_size = 17;
    settings_preset_apply(&s, p);
    CHECK(s.font_size == 17); /* presets keep your font */
  }
}

static void test_wire(void) {
  uint8_t head[WIRE_HEADER], buf[WIRE_MAX_PAYLOAD_FIXED + 16], type;
  uint32_t len;
  wire_header(head, MSG_DATA, 0x01020304u);
  CHECK(head[1] == 1 && head[4] == 4); /* big endian, as PROTOCOL.md says */
  wire_read_header(head, &type, &len);
  CHECK(type == MSG_DATA && len == 0x01020304u);

  WireMsg in = { .type = MSG_NEW, .id = 7, .cols = 120, .rows = 30, .cell_w = 9, .cell_h = 18 }, out;
  size_t n = wire_fixed(&in, buf);
  memcpy(buf + n, "c\0m\0d\0", 6);
  CHECK(wire_parse(MSG_NEW, buf, n + 6, &out));
  CHECK(out.id == 7 && out.cols == 120 && out.cell_h == 18 && out.len == 6 && out.folder_len == 0);
  CHECK(!wire_parse(MSG_NEW, buf, n + 5, &out)); /* half a character */
  CHECK(!wire_parse(MSG_NEW, buf, n, &out));     /* no command */
  in.folder_len = 3;
  n = wire_fixed(&in, buf);
  memcpy(buf + n, "C:\\c\0", 5);
  CHECK(wire_parse(MSG_NEW, buf, n + 5, &out));
  CHECK(out.folder_len == 3 && out.len == 5 && !memcmp(out.data, "C:\\", 3));
  CHECK(!wire_parse(MSG_NEW, buf, n + 3, &out)); /* a folder and no command */
  CHECK(!wire_parse(MSG_NEW, buf, n + 2, &out)); /* the folder runs past the end */
  buf[n + 1] = 0;
  CHECK(!wire_parse(MSG_NEW, buf, n + 5, &out)); /* a NUL inside the folder */
  in.folder_len = 0;
  n = wire_fixed(&in, buf);
  CHECK(!wire_parse(MSG_NEW, buf, n - 1, &out));
  in.cols = 0;
  n = wire_fixed(&in, buf);
  CHECK(!wire_parse(MSG_NEW, buf, n + 6, &out)); /* impossible size */

  WireMsg w = { .type = MSG_WELCOME, .protocol = WIRE_PROTOCOL, .value = WELCOME_TAKEN, .next_id = 42 };
  n = wire_fixed(&w, buf);
  CHECK(wire_parse(MSG_WELCOME, buf, n, &out));
  CHECK(out.protocol == WIRE_PROTOCOL && out.value == WELCOME_TAKEN && out.next_id == 42);
  CHECK(!wire_parse(MSG_WELCOME, buf, n + 1, &out)); /* trailing bytes */
  CHECK(!wire_parse('?', buf, 0, &out));
  CHECK(wire_parse(MSG_END, NULL, 0, &out));

  WireMsg z = { .type = MSG_RESIZED, .id = 3, .cols = 80, .rows = 24, .cell_w = 9, .cell_h = 18 };
  n = wire_fixed(&z, buf);
  CHECK(wire_parse(MSG_RESIZED, buf, n, &out) && out.id == 3 && out.cols == 80 && out.rows == 24);
}

/* The control messages: each one makes the trip, and so does nothing it should not. */
static bool same_control(const WireMsg *a, const WireMsg *b) {
  return a->type == b->type && a->tag == b->tag && a->revision == b->revision && a->host == b->host && a->arg == b->arg &&
         a->kind == b->kind && a->flags == b->flags && a->id == b->id && a->value == b->value &&
         a->len == b->len;
}

static void test_wire_control(void) {
  static const uint8_t bytes[] = "hello";
  static const uint8_t no_panes[2] = { 0, 0 };
  const WireMsg all[] = {
    { .type = MSG_CTL_LIST, .tag = 1 },
    { .type = MSG_CTL_CAPTURE, .tag = 2, .id = 3, .kind = CTLCAP_HTML, .flags = CTLCAPF_TRIM | CTLCAPF_SCROLLBACK, .arg = 500 },
    { .type = MSG_CTL_SEND, .tag = 0xFFFFFFFFu, .id = 4, .data = bytes, .len = 5 },
    { .type = MSG_CTL_KEY, .tag = 5, .id = 6, .arg = 0x1F600, .kind = CTLKEY_RELEASE, .flags = CTLMOD_CTRL | CTLMOD_SUPER },
    { .type = MSG_CTL_PASTE, .tag = 7, .id = 8, .data = bytes, .len = 5 },
    { .type = MSG_CTL_WAIT, .tag = 9, .id = 10, .arg = 30000 },
    { .type = MSG_CTL_KILL, .tag = 11, .id = 12 },
    { .type = MSG_CTL_WATCH, .tag = 13, .arg = (1u << CTLEV_COUNT) - 1 },
    { .type = MSG_CTL_UNWATCH, .tag = 14 },
    { .type = MSG_CTL_DATA, .tag = 15, .data = bytes, .len = 5 },
    { .type = MSG_CTL_DATA_END, .tag = 16, .arg = 64u << 20 },
    { .type = MSG_CTL_WAITED, .tag = 17, .id = 18, .kind = CTLWAIT_EXITED, .value = 0xC000013Au },
    { .type = MSG_CTL_WAITED, .tag = 17, .id = 18, .kind = CTLWAIT_TIMEOUT },
    { .type = MSG_CTL_LISTED, .tag = 22, .revision = 5, .host = 0xFEDCBA9876543210ull, .data = no_panes, .len = 2 },
    { .type = MSG_CTL_EVENT, .revision = 0x0102030405060708ull, .kind = CTLEV_STATUS, .id = 19, .value = 20 },
    { .type = MSG_CTL_RESULT, .tag = 21, .kind = CTL_UNSUPPORTED },
  };
  uint8_t buf[WIRE_MAX_PAYLOAD_FIXED + 8];
  WireMsg out;
  for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
    const WireMsg *m = &all[i];
    CHECK(wire_is_control(m->type));
    size_t n = wire_fixed(m, buf);
    memcpy(buf + n, m->data ? m->data : bytes, m->len);
    CHECK(wire_parse(m->type, buf, n + m->len, &out) && same_control(m, &out));
    CHECK(!wire_parse(m->type, buf, n + m->len + 1, &out) || m->len); /* one byte too many */
    for (size_t cut = 0; cut < n; cut++) CHECK(!wire_parse(m->type, buf, cut, &out)); /* cut short */
    if (!m->len) CHECK(!wire_parse(m->type, buf, n + 1, &out));
  }
  /* a message the window knows is not control, and the other way round */
  CHECK(!wire_is_control(MSG_DATA) && !wire_is_control(MSG_KILL) && !wire_is_control('?'));
  CHECK(wire_is_control(MSG_CTL_KILL) && (uint8_t)MSG_CTL_KILL != (uint8_t)MSG_KILL);

  /* values the enumerations do not name */
  WireMsg bad[] = {
    { .type = MSG_CTL_CAPTURE, .kind = CTLCAP_HTML + 1 },
    { .type = MSG_CTL_CAPTURE, .flags = 4 },
    { .type = MSG_CTL_KEY, .kind = CTLKEY_RELEASE + 1 },
    { .type = MSG_CTL_KEY, .flags = 16 },
    { .type = MSG_CTL_WATCH, .arg = 1u << CTLEV_COUNT },
    { .type = MSG_CTL_WAITED, .kind = CTLWAIT_GONE + 1 },
    { .type = MSG_CTL_WAITED, .kind = CTLWAIT_TIMEOUT, .value = 1 }, /* an exit code with no exit */
    { .type = MSG_CTL_EVENT, .revision = 0, .kind = CTLEV_ADDED },
    { .type = MSG_CTL_EVENT, .revision = 1, .kind = CTLEV_COUNT },
    { .type = MSG_CTL_RESULT, .kind = CTL_STATUS_COUNT },
  };
  for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
    size_t n = wire_fixed(&bad[i], buf);
    CHECK(!wire_parse(bad[i].type, buf, n, &out));
  }

  /* a list from a host that has no name is not a list */
  WireMsg nameless = { .type = MSG_CTL_LISTED, .tag = 1, .revision = 1, .host = 0 };
  size_t nn = wire_fixed(&nameless, buf);
  memcpy(buf + nn, no_panes, 2);
  CHECK(!wire_parse(MSG_CTL_LISTED, buf, nn + 2, &out));
  nameless.host = 1;
  nn = wire_fixed(&nameless, buf);
  memcpy(buf + nn, no_panes, 2);
  CHECK(wire_parse(MSG_CTL_LISTED, buf, nn + 2, &out) && out.host == 1);

  /* data: some, and not too much */
  static uint8_t big[8 + WIRE_CTL_SEND_MAX + 1];
  const uint8_t kinds[] = { MSG_CTL_SEND, MSG_CTL_PASTE };
  for (size_t k = 0; k < sizeof kinds; k++) {
    WireMsg s = { .type = kinds[k], .tag = 1, .id = 1 };
    size_t n = wire_fixed(&s, buf);
    CHECK(n == 8);
    memcpy(big, buf, n);
    CHECK(!wire_parse(s.type, big, n, &out)); /* nothing to send */
    CHECK(wire_parse(s.type, big, n + WIRE_CTL_SEND_MAX, &out) && out.len == WIRE_CTL_SEND_MAX);
    CHECK(!wire_parse(s.type, big, n + WIRE_CTL_SEND_MAX + 1, &out)); /* one byte too many */
    CHECK(n + WIRE_CTL_SEND_MAX == WIRE_MAX_TO_HOST); /* the largest request fits the host's limit exactly */
  }
  WireMsg d = { .type = MSG_CTL_DATA, .tag = 1 };
  size_t dn = wire_fixed(&d, big);
  CHECK(!wire_parse(MSG_CTL_DATA, big, dn, &out)); /* an empty chunk */
  CHECK(wire_parse(MSG_CTL_DATA, big, dn + WIRE_CTL_CHUNK, &out) && out.len == WIRE_CTL_CHUNK);
  CHECK(!wire_parse(MSG_CTL_DATA, big, dn + WIRE_CTL_CHUNK + 1, &out));
}

static void test_wire_panes(void) {
  static CtlPane in[MAX_PANES], out[MAX_PANES];
  static uint8_t wire[WIRE_MAX_CTL_LIST];
  size_t count = 99;
  CHECK(wire_ctl_panes_put(in, 0, wire) == 2 && wire_ctl_panes(wire, 2, out, MAX_PANES, &count) && count == 0);

  in[0] = (CtlPane){ .id = 1, .cols = 80, .rows = 24, .status = ST_WORKING };
  strcpy(in[0].title, "plain");
  in[1] = (CtlPane){ .id = 0xFFFFFFFFu, .cols = TERM_MAX_COLS, .rows = TERM_MAX_ROWS, .exited = true,
                     .busy = true, .exit_code = 0xC000013Au, .status = ST_BLOCKED };
  strcpy(in[1].title, "\xE4\xB8\xAD\xE6\x96\x87 \xF0\x9F\x98\x80"); /* two kanji and an emoji */
  in[2] = (CtlPane){ .id = 3, .cols = 2, .rows = 1 };
  memset(in[2].title, 'x', WIRE_CTL_TITLE_MAX); /* the longest title */
  size_t n = wire_ctl_panes_put(in, 3, wire);
  CHECK(n > 0 && wire_ctl_panes(wire, n, out, MAX_PANES, &count) && count == 3);
  CHECK(out[0].id == 1 && !strcmp(out[0].title, "plain") && out[0].status == ST_WORKING);
  CHECK(out[1].id == 0xFFFFFFFFu && out[1].exited && out[1].busy && out[1].exit_code == 0xC000013Au &&
        !strcmp(out[1].title, in[1].title));
  CHECK(strlen(out[2].title) == WIRE_CTL_TITLE_MAX);
  CHECK(!wire_ctl_panes(wire, n, out, 2, &count) && count == 0); /* more than the caller has room for */
  CHECK(wire_ctl_panes(wire, n, NULL, 0, &count) && count == 3);  /* checking alone needs no room */
  for (size_t cut = 0; cut < n; cut++) CHECK(!wire_ctl_panes(wire, cut, out, MAX_PANES, &count));
  CHECK(!wire_ctl_panes(wire, n + 1, out, MAX_PANES, &count));
  CHECK(!wire_ctl_panes(NULL, 0, out, MAX_PANES, &count));

  /* a list the parser would not accept is not written either */
  strcpy(in[0].title, "a\xC0\xAF");           /* overlong */
  CHECK(wire_ctl_panes_put(in, 1, wire) == 0);
  strcpy(in[0].title, "\xED\xA0\x80");        /* a surrogate */
  CHECK(wire_ctl_panes_put(in, 1, wire) == 0);
  strcpy(in[0].title, "\xF4\x90\x80\x80");    /* above U+10FFFF */
  CHECK(wire_ctl_panes_put(in, 1, wire) == 0);
  strcpy(in[0].title, "\xE4\xB8");            /* cut off */
  CHECK(wire_ctl_panes_put(in, 1, wire) == 0);
  strcpy(in[0].title, "ok");
  CHECK(wire_ctl_panes_put(in, MAX_PANES + 1, wire) == 0);
  in[0].cols = 0;
  CHECK(wire_ctl_panes_put(in, 1, wire) == 0); /* a size the parser refuses */
  in[0].cols = 80;
  in[0].rows = TERM_MAX_ROWS + 1;
  CHECK(wire_ctl_panes_put(in, 1, wire) == 0);
  in[0].rows = 24;
  in[0].status = ST_BLOCKED + 1;
  CHECK(wire_ctl_panes_put(in, 1, wire) == 0); /* a state that does not exist */
  in[0].status = ST_NONE;

  /* single bytes of a good record made wrong */
  n = wire_ctl_panes_put(in, 1, wire);
  CHECK(n > 0 && wire_ctl_panes(wire, n, out, 1, &count));
  /* offsets: count 0, id 2, cols 6, rows 8, exited 10, exit code 11, busy 15, status 16, title length 17 */
  const struct { size_t at; uint8_t to; } flip[] = {
    { 0, 1 },                /* 257 panes */
    { 7, 0 }, { 9, 0 },      /* no columns, no rows */
    { 10, 2 }, { 15, 2 },    /* exited and busy are 0 or 1 */
    { 16, 6 },               /* a state that does not exist */
    { 18, 9 },               /* a title longer than what is there */
    { 19, 0 },               /* a NUL in the title */
  };
  for (size_t i = 0; i < sizeof flip / sizeof flip[0]; i++) {
    static uint8_t copy[WIRE_MAX_CTL_LIST];
    memcpy(copy, wire, n);
    copy[flip[i].at] = flip[i].to;
    CHECK(!wire_ctl_panes(copy, n, out, MAX_PANES, &count));
  }
}


/* A block from "A=1|B=2": the '|' marks each end of an entry. */
static size_t block_of(const char *s, uint16_t *out) {
  size_t n = 0;
  for (; *s; s++) out[n++] = *s == '|' ? 0 : (uint16_t)(unsigned char)*s;
  if (n && out[n - 1] != 0) out[n++] = 0;
  out[n++] = 0;
  if (n == 1) out[n++] = 0;
  return n;
}

/* A block back as "A=1|B=2|" for comparing. */
static void text_of(const uint16_t *b, char *out) {
  size_t n = 0;
  for (; *b; b++) {
    while (*b) out[n++] = (char)*b++;
    out[n++] = '|';
  }
  out[n] = 0;
}

static bool merged(const char *base, const char *const *set, int nset, const char *want) {
  uint16_t b[512], o[512];
  uint16_t s[8][64];
  const uint16_t *sp[8];
  block_of(base, b);
  for (int i = 0; i < nset; i++) {
    size_t k = 0;
    for (; set[i][k]; k++) s[i][k] = (uint16_t)(unsigned char)set[i][k];
    s[i][k] = 0;
    sp[i] = s[i];
  }
  size_t n = env_merge(b, sp, nset, o, 512);
  if (!want) return n == 0;
  char got[512];
  text_of(o, got);
  return n == env_length(o) && n > 0 && o[n - 1] == 0 && !strcmp(got, want);
}

static void test_envblock(void) {
  const char *two[] = { "BERTH_SESSION=3", "BERTH_PANE=12" }; /* given out of order */
  CHECK(merged("ALPHA=1|PATH=x|ZED=9|", two, 2, "ALPHA=1|BERTH_PANE=12|BERTH_SESSION=3|PATH=x|ZED=9|"));
  CHECK(merged("", two, 2, "BERTH_PANE=12|BERTH_SESSION=3|"));
  CHECK(merged("A=1|", two, 2, "A=1|BERTH_PANE=12|BERTH_SESSION=3|"));
  CHECK(merged("Z=1|", two, 2, "BERTH_PANE=12|BERTH_SESSION=3|Z=1|"));
  /* an old value of the same name goes, whatever its case, and so does a repeat */
  CHECK(merged("berth_pane=old|PATH=x|Berth_Session=old|", two, 2, "BERTH_PANE=12|BERTH_SESSION=3|PATH=x|"));
  const char *pane[] = { "BERTH_PANE=7" };
  CHECK(merged("BERTH_PANE=a|BERTH_PANE=b|X=1|", pane, 1, "BERTH_PANE=7|X=1|"));
  /* a name that only starts like ours stays */
  CHECK(merged("BERTH=2|BERTH_PANES=1|", pane, 1, "BERTH=2|BERTH_PANE=7|BERTH_PANES=1|"));
  /* drive folders ("=C:=C:\x") and entries without '=' are kept in place */
  CHECK(merged("=C:=C:\\x|PATH=x|", pane, 1, "=C:=C:\\x|BERTH_PANE=7|PATH=x|"));
  /* nothing to add */
  CHECK(merged("A=1|B=2|", NULL, 0, "A=1|B=2|"));
  /* a value may be empty or hold '=' */
  const char *odd[] = { "X=", "Y=a=b" };
  CHECK(merged("", odd, 2, "X=|Y=a=b|"));
  /* what is refused */
  const char *bad1[] = { "NOEQUALS" }, *bad2[] = { "=X=1" }, *bad3[] = { "=" }, *bad4[] = { "" };
  CHECK(merged("A=1|", bad1, 1, NULL) && merged("A=1|", bad2, 1, NULL) && merged("A=1|", bad3, 1, NULL) && merged("A=1|", bad4, 1, NULL));
  /* too small: never writes past cap, and says so */
  uint16_t b[64], o[16];
  block_of("AAAAAAAAAA=1|BBBBBBBBBB=2|", b);
  const uint16_t one[] = { 'C', '=', '1', 0 };
  const uint16_t *set[] = { one };
  size_t need = env_merge(b, set, 1, (uint16_t[64]){ 0 }, 64);
  CHECK(need == 13 + 13 + 4 + 1);
  for (size_t cap = 0; cap < need; cap++) {
    uint16_t guard[80];
    memset(guard, 0x55, sizeof guard);
    CHECK(env_merge(b, set, 1, guard, cap) == 0);
    for (size_t i = cap; i < 80; i++) CHECK(guard[i] == 0x5555);
  }
  CHECK(env_merge(b, set, 1, o, 16) == 0);
  CHECK(env_length(b) == 13 + 13 + 1 && env_length(NULL) == 2);
  CHECK(env_merge(NULL, NULL, 0, o, 2) == 2 && o[0] == 0 && o[1] == 0 && env_merge(NULL, NULL, 0, o, 1) == 0);
}

static void test_pane_state(void) {
  static PaneMeta s, back;
  static uint8_t wire[WIRE_MAX_STATE];
  s.progress = -1;
  s.title[0] = 'h';
  s.title[1] = 0x4E2D;
  report(&s.status, "a", ST_BLOCKED);
  s.status.unseen = true;
  size_t n = wire_state_put(&s, wire);
  CHECK(wire_state(wire, n, &back));
  CHECK(!memcmp(&back, &s, sizeof s));
  for (size_t i = 0; i < n; i++) CHECK(!wire_state(wire, i, &back)); /* cut short */
  CHECK(!wire_state(wire, n + 1, &back));                            /* too long */

  /* offsets: title length 2 + 4, then progress, unseen, records, state */
  uint8_t was = wire[7];
  wire[7] = 2;
  CHECK(!wire_state(wire, n, &back)); /* unseen is not 0 or 1 */
  wire[7] = was;
  was = wire[8];
  wire[8] = 99;
  CHECK(!wire_state(wire, n, &back)); /* too many records */
  wire[8] = was;
  wire[9] = 0;
  CHECK(!wire_state(wire, n, &back)); /* no such state */

  /* the largest there is fits */
  memset(&s, 0, sizeof s);
  for (int i = 0; i < 255; i++) s.title[i] = 'x';
  s.progress = 101;
  s.status.count = STATUS_MAX_RECORDS;
  for (int i = 0; i < STATUS_MAX_RECORDS; i++) {
    StatusRecord *r = &s.status.rec[i];
    r->state = ST_WORKING;
    r->progress = 100;
    memset(r->id, 'i', sizeof r->id - 1);
    memset(r->app, 'a', sizeof r->app - 1);
    memset(r->title, 't', sizeof r->title - 1);
    memset(r->msg, 'm', sizeof r->msg - 1);
  }
  n = wire_state_put(&s, wire);
  CHECK(n == WIRE_MAX_STATE);
  CHECK(wire_state(wire, n, &back) && !memcmp(&back, &s, sizeof s));
}

/* A dropped file may be named anything, and Enter comes next. */
static void test_dropped(void) {
  static const struct { const wchar_t *path, *want; } cases[] = {
    { L"C:\\a\\file.txt", L"C:\\a\\file.txt" },
    { L"C:\\Program Files", L"\"C:\\Program Files\"" },
    { L"C:\\it's & (new)", L"\"C:\\it's & (new)\"" },
    { L"C:\\$(calc).txt", L"'C:\\$(calc).txt'" },
    { L"C:\\a`b's", L"'C:\\a`b''s'" },
    { L"C:\\$x\x2019" L"", L"'C:\\$x\x2019" L"\x2019" L"'" },
    { L"C:\\\x201d" L";calc", L"'C:\\\x201d" L";calc'" },
    { L"C:\\$x&calc", NULL },
    { L"C:\\`^", NULL },
    { L"", NULL },
  };
  wchar_t out[128];
  for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
    bool ok = text_quote_path((const uint16_t *)cases[i].path, (uint16_t *)out, 128);
    CHECK(cases[i].want ? ok && !wcscmp(out, cases[i].want) : !ok);
  }
  /* exactly enough room, and one short of it */
  CHECK(text_quote_path((const uint16_t *)L"a b", (uint16_t *)out, 6));
  CHECK(!text_quote_path((const uint16_t *)L"a b", (uint16_t *)out, 5));

  static const struct { const wchar_t *line, *want; } lines[] = {
    { L"berth.exe -d x", NULL },
    { L"berth.exe -- cmd /k dir", L"cmd /k dir" },
    { L"-- a", L"a" },
    { L"\"C:\\a -- b\\berth.exe\" --  \"x y\" z", L"\"x y\" z" },
    { L"berth.exe -d \"q -- r\"", NULL },
    { L"berth.exe --dir x --", NULL },
    { L"berth.exe --session --x", NULL },
    { L"berth.exe \\\" -- a", L"a" },
  };
  for (size_t i = 0; i < sizeof lines / sizeof lines[0]; i++) {
    const wchar_t *rest = (const wchar_t *)text_after_dashes((const uint16_t *)lines[i].line);
    CHECK(lines[i].want ? rest && !wcscmp(rest, lines[i].want) : !rest);
  }
}

static void test_workspace(void) {
  static Workspace a, b;
  static char text[WORKSPACE_MAX_TEXT], again[WORKSPACE_MAX_TEXT];
  a.ntabs = 2;
  a.cur = 1;
  a.x = -1200; a.y = 40; a.w = 900; a.h = 600; a.maximized = true;
  layout_init(&a.tab[0].layout, 1);
  layout_split(&a.tab[0].layout, 1, 2, true);
  layout_split(&a.tab[0].layout, 2, 3, false);
  a.tab[0].focus = 3;
  a.tab[0].zoomed = true;
  layout_init(&a.tab[1].layout, 9);
  a.tab[1].focus = 9;
  size_t n = workspace_format(&a, text, sizeof text);
  CHECK(n > 0);
  CHECK(workspace_parse(&b, text, n));
  CHECK(b.ntabs == 2 && b.cur == 1 && b.x == -1200 && b.maximized && b.tab[0].zoomed);
  CHECK(workspace_format(&b, again, sizeof again) == n && memcmp(text, again, n) == 0);
  CHECK(workspace_format(&a, again, 20) == 0);

  int ids[LAYOUT_MAX_PANES];
  int alive[] = { 1, 3, 4 }; /* 2 and 9 are gone, 4 is new */
  workspace_reconcile(&b, alive, 3);
  CHECK(b.ntabs == 2 && b.cur == 0);
  CHECK(layout_panes(&b.tab[0].layout, ids, LAYOUT_MAX_PANES) == 2 && ids[0] == 1 && ids[1] == 3);
  CHECK(b.tab[0].focus == 3);
  CHECK(layout_panes(&b.tab[1].layout, ids, LAYOUT_MAX_PANES) == 1 && ids[0] == 4);
  workspace_reconcile(&b, alive, 0);
  CHECK(b.ntabs == 0 && b.cur == 0);

  static const char *bad[] = {
    "", "berth-workspace 2", "berth-workspace 1 window 0 0 1 1 0 current 0 tab 1 0 p 0",
    "berth-workspace 1 window 0 0 1 1 0 current 0 tab 1 0 v 500 p 1 p 1",
    "berth-workspace 1 window 0 0 1 1 0 current 0 tab 1 0 v 500 p 1",
    "berth-workspace 1 window 0 0 1 1 0 current 0 tab 1 0 v 950 p 1 p 2",
    "berth-workspace 1 window 0 0 1 1 0 current 0 junk",
    "berth-workspace 1 window 0 0 1 1 0 current 99999999999",
  };
  for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++)
    CHECK(!workspace_parse(&b, bad[i], strlen(bad[i])) && b.ntabs == 0);

  /* a tab's name comes back as it was given, and only named tabs mention one */
  a.tab[1].name[0] = 0;
  wcscpy_s(a.tab[0].name, TAB_NAME_MAX, L"db \x00e9 7\nname 1");
  n = workspace_format(&a, text, sizeof text);
  CHECK(n && workspace_parse(&b, text, n) == false); /* no line breaks in a name */
  wcscpy_s(a.tab[0].name, TAB_NAME_MAX, L"db \x00e9 7");
  n = workspace_format(&a, text, sizeof text);
  CHECK(workspace_parse(&b, text, n) && !wcscmp(b.tab[0].name, a.tab[0].name) && !b.tab[1].name[0]);
  static const char *long_name = "berth-workspace 1 window 0 0 1 1 0 current 0 tab 1 0 p 1 name 32 65";
  CHECK(!workspace_parse(&b, long_name, strlen(long_name)));

  /* a tree deeper than a tab can hold is refused, not overrun */
  size_t m = (size_t)snprintf(text, sizeof text, "berth-workspace 1 window 0 0 1 1 0 current 0 tab 1 0");
  for (int i = 0; i < 100; i++) m += (size_t)snprintf(text + m, sizeof text - m, " v 500");
  CHECK(!workspace_parse(&b, text, m));
}

/* layout_check is what the assertions rely on: it must notice damage. */
static void test_layout_check(void) {
  Layout good, bad;
  layout_init(&good, 1);
  CHECK(layout_check(&good));
  CHECK(layout_split(&good, 1, 2, true) && layout_split(&good, 2, 3, false));
  CHECK(layout_check(&good));
  int root = good.root, a = good.node[root].a, b = good.node[root].b;
  bad = good; bad.node[a].parent = b;       CHECK(!layout_check(&bad)); /* wrong parent */
  bad = good; bad.node[root].b = a;         CHECK(!layout_check(&bad)); /* shared child */
  bad = good; bad.node[root].a = root;      CHECK(!layout_check(&bad)); /* a cycle */
  bad = good; bad.node[root].ratio = 1.5f;  CHECK(!layout_check(&bad));
  bad = good; bad.node[a].used = false;     CHECK(!layout_check(&bad));
  bad = good; bad.root = -1;                CHECK(!layout_check(&bad)); /* orphans */
  CHECK(layout_remove(&good, 2) && layout_remove(&good, 3));
  CHECK(layout_remove(&good, 1) == 0 && layout_check(&good));
}

static DWORD WINAPI produce(LPVOID arg) {
  Queue *q = arg;
  for (uint32_t i = 0; i < 100000; i++) {
    uint32_t pair[2] = { i, ~i };
    while (!queue_push(q, &pair[0], 4, &pair[1], 4)) Sleep(0); /* full */
  }
  return 0;
}

static void test_queue(void) {
  Queue q;
  const uint8_t *batch;
  queue_init(&q, 8);
  CHECK(queue_take(&q, &batch, 0) == 0);
  CHECK(queue_push(&q, "ab", 2, "cd", 2));
  CHECK(!queue_push(&q, "12345", 5, NULL, 0));        /* all or nothing */
  CHECK(queue_pushed(&q) == 4 && queue_pending(&q) == 4);
  CHECK(!queue_wait_below(&q, 0, 0));
  CHECK(queue_take(&q, &batch, 0) == 4 && !memcmp(batch, "abcd", 4));
  CHECK(queue_push(&q, "efgh", 4, NULL, 0));          /* while the batch is out */
  CHECK(!queue_push(&q, "i", 1, NULL, 0));            /* which still counts */
  CHECK(!memcmp(batch, "abcd", 4));                   /* and is left alone */
  queue_done(&q, 1);
  CHECK(queue_finished(&q) == 1 && queue_pending(&q) == 7);
  queue_done(&q, 3);
  CHECK(queue_wait_below(&q, 4, 0));
  CHECK(queue_take(&q, &batch, 0) == 4 && !memcmp(batch, "efgh", 4));
  queue_done(&q, 4);
  queue_stop(&q);
  CHECK(!queue_push(&q, "x", 1, NULL, 0) && queue_pending(&q) == 0);
  CHECK(queue_take(&q, &batch, INFINITE) == 0 && !queue_wait_below(&q, 8, INFINITE));
  queue_free(&q);

  /* two threads and a queue far smaller than what goes through it */
  queue_init(&q, 256);
  HANDLE t = CreateThread(NULL, 0, produce, &q, 0, NULL);
  uint32_t next = 0;
  bool intact = true;
  while (t && next < 100000) {
    size_t n = queue_take(&q, &batch, 5000);
    if (!n || n % 8) break;
    for (size_t at = 0; at < n; at += 8, next++) {
      uint32_t pair[2];
      memcpy(pair, batch + at, 8);
      intact = intact && pair[0] == next && pair[1] == ~next;
    }
    queue_done(&q, n);
  }
  CHECK(intact && next == 100000);
  queue_stop(&q);
  if (t) { WaitForSingleObject(t, 5000); CloseHandle(t); }
  queue_free(&q);
}

static bool utf16_is(const char *in, size_t len, int cap, const wchar_t *want) {
  uint16_t out[16];
  int n = text_utf16((const uint8_t *)in, len, out, cap);
  return n == (int)wcslen(want) && !memcmp(out, want, ((size_t)n + 1) * sizeof *out);
}

static void test_utf16(void) {
  CHECK(utf16_is("a\xC3\xA9\xE4\xB8\xAD", 6, 16, L"a\u00E9\u4E2D"));
  CHECK(utf16_is("\xF0\x9F\x98\x80", 4, 16, L"\xD83D\xDE00"));
  CHECK(utf16_is("ab\xF0\x9F\x98\x80", 6, 4, L"ab"));      /* a pair is not split */
  CHECK(utf16_is("abc", 3, 3, L"ab"));
  CHECK(utf16_is("abc", 3, 1, L""));
  CHECK(utf16_is("\x80z", 2, 16, L"\xFFFDz"));                /* a stray byte */
  CHECK(utf16_is("\xC0\xAF", 2, 16, L"\xFFFD\xFFFD"));        /* overlong */
  CHECK(utf16_is("\xED\xA0\x80", 3, 16, L"\xFFFD\xFFFD\xFFFD")); /* a surrogate */
  CHECK(utf16_is("\xE4\xB8", 2, 16, L"\xFFFD\xFFFD"));        /* cut off */
}

static bool alive_odd(int pane, void *ctx) { (void)ctx; return pane % 2 == 1; }
static bool alive_all(int pane, void *ctx) { (void)pane; (void)ctx; return true; }

static void test_focushist(void) {
  FocusHist h;
  focushist_init(&h);
  CHECK(focushist_step(&h, -1, alive_all, NULL) == 0);
  focushist_visit(&h, 1); focushist_visit(&h, 1); focushist_visit(&h, 2); focushist_visit(&h, 3);
  CHECK(h.n == 3);
  CHECK(focushist_step(&h, 1, alive_all, NULL) == 0);
  CHECK(focushist_step(&h, -1, alive_all, NULL) == 2);
  CHECK(focushist_step(&h, -1, alive_all, NULL) == 1);
  CHECK(focushist_step(&h, -1, alive_all, NULL) == 0);
  CHECK(focushist_step(&h, 1, alive_all, NULL) == 2);
  focushist_visit(&h, 2); /* focusing where we already are changes nothing */
  CHECK(h.n == 3 && h.at == 1);
  focushist_visit(&h, 7); /* a new visit drops what lay ahead */
  CHECK(h.n == 3 && focushist_step(&h, 1, alive_all, NULL) == 0);
  CHECK(focushist_step(&h, -1, alive_all, NULL) == 2);

  /* closed panes are skipped and forgotten */
  focushist_init(&h);
  focushist_visit(&h, 1); focushist_visit(&h, 2); focushist_visit(&h, 4); focushist_visit(&h, 5);
  CHECK(focushist_step(&h, -1, alive_odd, NULL) == 1); /* 4 and 2 are gone */
  CHECK(h.n == 2 && h.at == 0);
  CHECK(focushist_step(&h, 1, alive_odd, NULL) == 5);
  /* a pane that died and then left the same id twice in a row collapses */
  focushist_init(&h);
  focushist_visit(&h, 1); focushist_visit(&h, 2); focushist_visit(&h, 1);
  CHECK(focushist_step(&h, -1, alive_odd, NULL) == 0); /* 2 dead, then 1 is where we are */

  /* a full ring forgets the oldest */
  focushist_init(&h);
  for (int i = 1; i <= FOCUSHIST_MAX + 5; i++) focushist_visit(&h, i);
  CHECK(h.n == FOCUSHIST_MAX && h.id[0] == 6 && h.id[h.at] == FOCUSHIST_MAX + 5);
  focushist_visit(&h, 0); focushist_visit(&h, -3); /* no such pane */
  CHECK(h.n == FOCUSHIST_MAX);
}

static bool utf8_is(const wchar_t *in, size_t cap, const char *want) {
  char out[16];
  size_t n = text_utf8((const uint16_t *)in, out, cap);
  return n == strlen(want) && !strcmp(out, want);
}

static void test_utf8(void) {
  CHECK(utf8_is(L"a\u00E9\u4E2D", 16, "a\xC3\xA9\xE4\xB8\xAD"));
  CHECK(utf8_is(L"\xD83D\xDE00", 16, "\xF0\x9F\x98\x80"));
  CHECK(utf8_is(L"ab\xD83D\xDE00", 5, "ab"));        /* a character is not split: it needs 4 and a terminator */
  CHECK(utf8_is(L"abc", 3, "ab"));
  CHECK(utf8_is(L"abc", 1, ""));
  CHECK(utf8_is(L"\xD83Dz", 16, "\xEF\xBF\xBDz"));   /* half a pair */
  CHECK(utf8_is(L"\xDE00z", 16, "\xEF\xBF\xBDz"));
  CHECK(utf8_is(L"", 16, ""));
  uint8_t b[4];
  CHECK(text_put_utf8(0x7F, b) == 1 && text_put_utf8(0x80, b) == 2 && text_put_utf8(0x7FF, b) == 2 &&
        text_put_utf8(0x800, b) == 3 && text_put_utf8(0xFFFF, b) == 3 && text_put_utf8(0x10000, b) == 4 &&
        text_put_utf8(0x10FFFF, b) == 4 && b[0] == 0xF4 && b[1] == 0x8F && b[2] == 0xBF && b[3] == 0xBF);
}

static void test_undoclose(void) {
  Layout l;
  layout_init(&l, 1);
  CHECK(layout_split(&l, 1, 2, true));  /* 1 | 2 */
  CHECK(layout_split(&l, 2, 3, false)); /* 2 over 3 */
  Box area = { 0, 0, 1000, 600 };
  layout_arrange(&l, area, 2);

  /* 3 sits below 2: it goes back below 2 */
  UndoClose it = { .pane = 3, .tab = 0 };
  undoclose_where(&l, 3, &it);
  CHECK(it.neighbor == 2 && !it.side_by_side);
  /* 1 is a whole branch beside 2 over 3: back it goes next to 2 (the first pane of the other branch) */
  UndoClose one = { .pane = 1 };
  undoclose_where(&l, 1, &one);
  CHECK(one.neighbor == 2 && one.side_by_side);
  layout_remove(&l, 3);
  layout_arrange(&l, area, 2);
  CHECK(undoclose_restore(&l, &it) && layout_count(&l) == 3 && layout_check(&l));
  int ids[LAYOUT_MAX_PANES];
  CHECK(layout_panes(&l, ids, LAYOUT_MAX_PANES) == 3);

  /* alone in its tab: no neighbor, the caller makes a tab */
  Layout solo;
  layout_init(&solo, 9);
  layout_arrange(&solo, area, 2);
  UndoClose alone = { .pane = 9 };
  undoclose_where(&solo, 9, &alone);
  CHECK(alone.neighbor == 0 && !undoclose_restore(&solo, &alone));

  /* the neighbor is gone, or the tab full */
  Layout other;
  layout_init(&other, 5);
  CHECK(!undoclose_restore(&other, &it));
  Layout full;
  layout_init(&full, 1);
  for (int p = 2; p <= LAYOUT_MAX_PANES; p++) CHECK(layout_split(&full, 1, p, p % 2));
  UndoClose into_full = { .pane = 99, .neighbor = 1, .side_by_side = true };
  CHECK(!undoclose_restore(&full, &into_full));

  /* the slot: a pane waits UNDO_CLOSE_MS, one at a time */
  UndoClose u = { 0 }, got;
  CHECK(!undoclose_take(&u, 0, &got) && undoclose_expired(&u, 1000000) == 0);
  CHECK(undoclose_put(&u, &it, 1000) == 0);
  CHECK(undoclose_expired(&u, 1000 + UNDO_CLOSE_MS - 1) == 0);
  CHECK(undoclose_take(&u, 1000 + UNDO_CLOSE_MS - 1, &got) && got.pane == 3 && !u.set);
  CHECK(undoclose_put(&u, &it, 1000) == 0);
  UndoClose second = { .pane = 7 };
  CHECK(undoclose_put(&u, &second, 2000) == 3); /* the older one must end now */
  CHECK(u.pane == 7 && u.expires == 2000 + UNDO_CLOSE_MS);
  CHECK(!undoclose_take(&u, 2000 + UNDO_CLOSE_MS, &got) && !u.set); /* too late: it is for ending */
  CHECK(undoclose_put(&u, &second, 0) == 0);
  CHECK(undoclose_expired(&u, UNDO_CLOSE_MS) == 7 && !u.set);
  CHECK(undoclose_put(&u, &second, 0) == 0);
  CHECK(undoclose_flush(&u) == 7 && undoclose_flush(&u) == 0);
}

int main(void) {
  test_utf8();
  test_utf16();
  test_queue();
  test_layout_check();
  test_status();
  test_text();
  test_focushist();
  test_undoclose();
  test_layout();
  test_settings();
  test_wire();
  test_wire_control();
  test_wire_panes();
  test_envblock();
  test_pane_state();
  test_dropped();
  test_workspace();
  printf("%d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
