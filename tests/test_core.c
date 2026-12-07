/* test_core.c - unit tests for the parts with no Windows in them. */
#include "../src/layout.h"
#include "../src/settings.h"
#include "../src/status.h"
#include "../src/theme.h"
#include <stdio.h>
#include <string.h>

static int checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

static StatusStr str(const char *s) { return (StatusStr){ s, strlen(s) }; }

static void report(StatusSet *s, const char *id, StatusState st) {
  StatusReport r = { .state = st, .progress = -1, .id = str(id) };
  status_apply(s, &r);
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

int main(void) {
  test_status();
  test_layout();
  test_settings();
  printf("%d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
