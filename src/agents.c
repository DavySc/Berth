/* agents.c - see agents.h. */
#include "agents.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

void agents_defaults(Agents *out) {
  memset(out, 0, sizeof *out);
  snprintf(out->a[0].name, AGENT_NAME, "claude");
  snprintf(out->a[0].arg[0], AGENT_ARG_LEN, "claude");
  snprintf(out->a[0].arg[1], AGENT_ARG_LEN, "{prompt}");
  out->a[0].n = 2;
  out->n = 1;
  snprintf(out->def, AGENT_NAME, "claude");
}

static bool name_ok(const char *s, size_t n) {
  if (!n || n >= AGENT_NAME) return false;
  for (size_t i = 0; i < n; i++)
    if (!islower((unsigned char)s[i]) && !isdigit((unsigned char)s[i]) && (i == 0 || (s[i] != '-' && s[i] != '_'))) return false;
  return true;
}

static int fail_at(char *err, size_t cap, const char *why) {
  snprintf(err, cap, "%s", why);
  return 1;
}

/* One line's words, after the `=`. Returns how many, or -1 (err says why). */
static int words(const char *p, Agent *a, char *err, size_t cap) {
  a->n = 0;
  for (;;) {
    while (*p == ' ' || *p == '\t') p++;
    if (!*p) return a->n;
    if (a->n >= AGENT_ARGS) { fail_at(err, cap, "too many words"); return -1; }
    char *w = a->arg[a->n];
    size_t k = 0;
    bool quoted = *p == '"';
    if (quoted) p++;
    while (*p && (quoted ? *p != '"' : *p != ' ' && *p != '\t')) {
      if (k + 1 >= AGENT_ARG_LEN) { fail_at(err, cap, "a word is too long"); return -1; }
      w[k++] = *p++;
    }
    if (quoted && *p != '"') { fail_at(err, cap, "a quote is not closed"); return -1; }
    if (quoted) p++;
    w[k] = 0;
    a->n++;
  }
}

static int parse_lines(const char *text, Agents *out, char *err, size_t cap, bool set) {
  int line = 0;
  err[0] = 0;
  if (!strncmp(text, "\xEF\xBB\xBF", 3)) text += 3; /* Notepad's mark */
  for (const char *p = text; *p;) {
    line++;
    const char *end = strchr(p, '\n');
    size_t len = end ? (size_t)(end - p) : strlen(p);
    char buf[1024];
    if (len >= sizeof buf) { fail_at(err, cap, "a line is too long"); return line; }
    memcpy(buf, p, len);
    buf[len] = 0;
    if (len && buf[len - 1] == '\r') buf[len - 1] = 0;
    p = end ? end + 1 : p + len;
    char *s = buf;
    while (*s == ' ' || *s == '\t') s++;
    if (!*s || *s == '#') continue;
    char *eq = strchr(s, '=');
    if (!eq) { fail_at(err, cap, "expected  name = program arguments"); return line; }
    char *e = eq;
    while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
    if (!name_ok(s, (size_t)(e - s))) { fail_at(err, cap, "a name is lower case letters and digits, and - or _ after the first"); return line; }
    char name[AGENT_NAME];
    memcpy(name, s, (size_t)(e - s));
    name[e - s] = 0;
    Agent a = { 0 };
    int n = words(eq + 1, &a, err, cap);
    if (n < 0) return line;
    if (!set && !strcmp(name, "default")) {
      if (n != 1 || !name_ok(a.arg[0], strlen(a.arg[0]))) { fail_at(err, cap, "default = the name of an agent"); return line; }
      snprintf(out->def, AGENT_NAME, "%s", a.arg[0]);
      continue;
    }
    if (!n) { fail_at(err, cap, "no program after ="); return line; }
    snprintf(a.name, AGENT_NAME, "%s", name);
    int at = -1;
    for (int i = 0; i < out->n; i++)
      if (!strcmp(out->a[i].name, name)) at = i;
    if (at < 0) {
      if (out->n >= AGENTS_MAX) { fail_at(err, cap, "too many agents"); return line; }
      at = out->n++;
    }
    out->a[at] = a;
  }
  if (!set && !agents_find(out, "")) { snprintf(err, cap, "default = %s, which is not defined", out->def); return line ? line : 1; }
  return 0;
}

int agents_parse(const char *text, Agents *out, char *err, size_t cap) { return parse_lines(text, out, err, cap, false); }

int agents_parse_set(const char *text, Agents *out, char *err, size_t cap) {
  memset(out, 0, sizeof *out);
  return parse_lines(text, out, err, cap, true);
}

const Agent *agents_find(const Agents *a, const char *name) {
  if (!name || !*name) name = a->def;
  for (int i = 0; i < a->n; i++)
    if (!strcmp(a->a[i].name, name)) return &a->a[i];
  return NULL;
}

static bool replace(const char *in, int64_t id, const char *prompt, char *out, size_t cap) {
  size_t k = 0;
  for (const char *p = in; *p;) {
    if (k + 1 >= cap) { out[k] = 0; return false; }
    const char *with = NULL;
    char num[24];
    size_t skip = 0;
    if (!strncmp(p, "{prompt}", 8)) { with = prompt; skip = 8; }
    else if (!strncmp(p, "{task}", 6)) { snprintf(num, sizeof num, "%lld", (long long)id); with = num; skip = 6; }
    if (!with) { out[k++] = *p++; continue; }
    for (; *with; with++) {
      if (k + 1 >= cap) { out[k] = 0; return false; }
      out[k++] = *with;
    }
    p += skip;
  }
  out[k] = 0;
  return true;
}

int agents_expand(const Agent *a, int64_t id, char store[AGENT_ARGS][AGENT_EXPANDED], const char *argv[AGENT_ARGS]) {
  char prompt[AGENT_EXPANDED];
  agents_prompt(id, prompt, sizeof prompt);
  for (int i = 0; i < a->n; i++) {
    if (!replace(a->arg[i], id, prompt, store[i], AGENT_EXPANDED)) return -1;
    argv[i] = store[i];
  }
  return a->n;
}

void agents_prompt(int64_t id, char *out, size_t cap) {
  snprintf(out, cap,
           "Your task is #%lld in the lb task log. Run lb show to read it. Work on it, record what you learn with lb note, "
           "and finish with lb done and a short result. If you cannot continue, run lb release.",
           (long long)id);
}
