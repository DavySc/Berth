/* test_conformance.c - the conformance tables, run. First the reader is
 * checked here (what parses, what is refused, what formats back), then every
 * case in tests\conformance runs against this build. A case that says what
 * this build does not do fails the run; one marked known-divergence is
 * reported instead, and one of those that passes says so, so its mark can go.
 *
 * Usage:  test_conformance [table ...]    names, with or without .txt
 *
 * The reader is pure; the walk of the directory is not, so this file may
 * touch Windows (tests\test_link.c does the same). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "../src/conformance.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

static Conformance table;
static char text[1 << 20];      /* one table file */
static char again[1 << 20];     /* its canonical form */
static char once_more[1 << 20];
static char err[256];

static bool ok(const char *t) { return conformance_parse(t, strlen(t), &table, err, sizeof err); }
static bool refused(const char *t) { return !ok(t); }
static bool says(const char *t, const char *word) {
  if (ok(t)) return false;
  return strstr(err, word) != NULL;
}

/* ------------------------------------------------------------------ the reader */
static void reader(void) {
  CHECK(ok("case one\n  feed a\n  expect cursor 0 0\n"));
  CHECK(table.ncases == 1);
  CHECK(table.cases[0].nsteps == 2);
  CHECK(table.cases[0].steps[0].kind == CONF_FEED && table.cases[0].steps[0].n == 1);
  CHECK(table.cases[0].steps[1].kind == CONF_CURSOR);
  CHECK(table.cases[0].steps[1].a == 0 && table.cases[0].steps[1].b == 0);

  CHECK(ok("case s\n  size 10 5\n  feed a\n"));
  CHECK(table.cases[0].cols == 10 && table.cases[0].rows == 5);
  CHECK(ok("case d\n  split\n  known-divergence for a reason\n  feed \\e[2J\n  expect reply \"\"\n"));
  CHECK(table.cases[0].split);
  CHECK(table.cases[0].divergence_len == 12);
  CHECK(table.cases[0].steps[1].kind == CONF_REPLY && table.cases[0].steps[1].n == 0);

  CHECK(ok("case p\n  feed \\e]9;4;50\\e\\\\\n  expect progress 50\n"));
  CHECK(table.cases[0].steps[1].kind == CONF_PROGRESS && table.cases[0].steps[1].prog == 50);
  CHECK(ok("case q\n  feed \\e[4h\n  expect mode insert on\n"));
  CHECK(table.cases[0].steps[1].kind == CONF_MODE && table.cases[0].steps[1].on);
  CHECK(ok("case u\n  feed \\e]9999;x\\e\\\\\n  expect unknown \"9999;x\" st\n"));
  CHECK(table.cases[0].steps[1].kind == CONF_UNKNOWN);
  CHECK(table.cases[0].steps[1].b == 0);
  CHECK(ok("case v\n  feed \\e]9999;x\\x07\n  expect unknown \"9999;x\" bel truncated\n"));
  CHECK(table.cases[0].steps[1].b == 1 && table.cases[0].steps[1].on);
  CHECK(ok("case w\n  feed a\n  expect unknown \"\"\n"));
  CHECK(refused("case x\n  expect unknown \"a\" st bel\n"));
  CHECK(refused("case x\n  expect unknown \"a\" twice st\n"));
  CHECK(refused("case x\n  expect unknown \"a\" truncated truncated\n"));

  CHECK(ok("case c\n  feed a\n  expect cell 0 0 bold=on underline=curly fg=1 bg=ff0000\n"));
  CHECK(table.cases[0].steps[1].kind == CONF_CELL);
  CHECK(table.cases[0].steps[1].cell.want == GHOSTTY_STYLE_FLAG_BOLD);
  CHECK(table.cases[0].steps[1].cell.underline == GHOSTTY_SGR_UNDERLINE_CURLY);
  CHECK(table.cases[0].steps[1].cell.fg_kind == 1 && table.cases[0].steps[1].cell.fg == 1);
  CHECK(table.cases[0].steps[1].cell.bg_kind == 2 && table.cases[0].steps[1].cell.bg == 0xff0000);

  /* what is refused: a misspelled check must never pass silently */
  CHECK(refused("  feed a\n"));
  CHECK(refused("case x\n  frobnicate a\n"));
  CHECK(says("case x\n  expect what 1\n", "unknown check"));
  CHECK(refused("case x\n  expect mode cheese on\n"));
  CHECK(refused("case x\n  feed a\\z\n"));
  CHECK(refused("case x\n  feed a\\x5\n"));
  CHECK(refused("case x\n  expect reply \"a\n"));
  CHECK(refused("case x\n  expect reply \"a\ty\"\n")); /* a control byte must be written \t */
  CHECK(refused("case x\n  expect cursor 1 2 3\n"));
  CHECK(refused("case x\n  expect cursor a b\n"));
  CHECK(refused("case x\n  size 2 24\n  size 3 24\n"));
  CHECK(refused("case x\n  feed a\n  size 3 24\n"));
  CHECK(refused("case x\n  case x\n  feed a\n"));
  CHECK(refused("case x\n"));
  CHECK(refused("# only a comment\n"));
  CHECK(refused(""));
  CHECK(refused("case x\n  split\n  feed a\n  feed b\n"));
  CHECK(refused("case x\n  expect row 0 \"\"\n"));
  CHECK(refused("case x\n  expect cell 0 0 shine=on\n"));
  CHECK(refused("case x\n  expect cell 0 0 bold=on bold=off\n"));
  CHECK(refused("case x\n  expect cell 0 0 fg=up\n"));
  CHECK(refused("case x\n  expect cell 0 0 underline=thick\n"));
  CHECK(refused("case x\n  feed\n"));
  CHECK(refused("case x\n  expect progress much\n"));
  CHECK(refused("case x\n  expect progress 300\n"));
  CHECK(refused("case x\n  split\n  known-divergence\n  feed a\n")); /* why is missing */

  { /* a split feed too long to cut at every byte */
    static char big[3200];
    int k = snprintf(big, sizeof big, "case x\n  split\n  feed ");
    memset(big + k, 'A', 600);
    strcpy(big + k + 600, "\n");
    CHECK(says(big, "at most"));
  }

  { /* what parses formats back to text that parses the same, and stays put */
    const char *t = "case a\n  size 20 5\n  split\n  known-divergence why not\n"
                    "  feed \\e[2J\n  expect cursor 0 0\n  expect reply \"\"\n"
                    "  expect cell 0 0 bold=on underline=curly fg=1 bg=ff0000\n"
                    "  expect progress none\n";
    CHECK(ok(t));
    size_t n = conformance_format(&table, again, sizeof again);
    CHECK(n > 0);
    CHECK(conformance_parse(again, n, &table, err, sizeof err));
    size_t m = conformance_format(&table, once_more, sizeof once_more);
    CHECK(m == n && !memcmp(again, once_more, n));
  }
}

/* ------------------------------------------------------------------ the tables */
static int ncases, nvariants, nfailed, ndiverges, nresolved;

static void run_file(const char *name) {
  char path[MAX_PATH];
  snprintf(path, sizeof path, "tests\\conformance\\%s", name);
  FILE *f = fopen(path, "rb");
  if (!f) {
    printf("FAIL %s: could not open\n", name);
    failures++;
    return;
  }
  size_t n = fread(text, 1, sizeof text - 1, f);
  fclose(f);
  text[n] = 0;
  if (!conformance_parse(text, n, &table, err, sizeof err)) {
    printf("FAIL %s: %s\n", name, err);
    failures++;
    return;
  }
  for (int i = 0; i < table.ncases; i++) {
    const ConfCase *c = &table.cases[i];
    ConfResult r;
    if (!conformance_run(c, &r)) {
      printf("FAIL %s: %.*s: %s\n", name, (int)c->name_len, c->name, r.detail);
      failures++;
      nfailed++;
      continue;
    }
    ncases++;
    nvariants += r.variants;
    if (r.status == CONF_FAIL) {
      printf("FAIL %s: %.*s: %s\n", name, (int)c->name_len, c->name, r.detail);
      failures++;
      nfailed++;
    } else if (r.status == CONF_DIVERGES) {
      printf("  differs, known: %s: %.*s: %s\n", name, (int)c->name_len, c->name, r.detail);
      ndiverges++;
    } else if (r.status == CONF_RESOLVED) {
      printf("  a known difference is gone: %s: %.*s - remove its mark\n", name, (int)c->name_len, c->name);
      nresolved++;
    }
  }
}

static bool wanted(int argc, char **argv, const char *name) {
  if (argc <= 1) return true;
  for (int i = 1; i < argc; i++) {
    if (!_stricmp(argv[i], name)) return true;
    size_t len = strlen(argv[i]);
    if (_stricmp(argv[i], "txt") && len < strlen(name) && !_strnicmp(argv[i], name, len) &&
        !_stricmp(name + len, ".txt"))
      return true;
  }
  return false;
}

int main(int argc, char **argv) {
  setvbuf(stdout, NULL, _IONBF, 0); /* a crash must not swallow what came before */
  reader();
  if (failures) {
    printf("conformance: the reader is broken\n");
    return 1;
  }
  WIN32_FIND_DATAA fd;
  HANDLE h = FindFirstFileA("tests\\conformance\\*.txt", &fd);
  if (h == INVALID_HANDLE_VALUE) {
    printf("FAIL no conformance tables in tests\\conformance\n");
    return 1;
  }
  int ran = 0;
  do {
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
    if (!wanted(argc, argv, fd.cFileName)) continue;
    run_file(fd.cFileName);
    ran++;
  } while (FindNextFileA(h, &fd));
  FindClose(h);
  if (!ran) {
    printf("FAIL no such table\n");
    return 1;
  }
  printf("conformance: %d checks, %d cases, %d variants, %d failures, %d divergences (%d resolved)\n",
         checks, ncases, nvariants, failures, ndiverges, nresolved);
  return failures ? 1 : 0;
}
