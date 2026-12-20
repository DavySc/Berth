/* lb_live.c - reads what `berthctl ls --json` prints: the host and the panes still running.
 * Pure. It knows the one shape berthctl writes and refuses anything else, so that a
 * garbled answer is "unknown" and never "nobody is alive". */
#include <stdlib.h>
#include <string.h>

#include "lb.h"

static bool hex16(const char *s) {
  for (int i = 0; i < LB_HOST_LEN; i++)
    if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return false;
  return true;
}

bool lb_live_parse(const char *json, LbLive *out) {
  static const char head[] = "{\"host\":\"";
  memset(out, 0, sizeof *out);
  if (strncmp(json, head, sizeof head - 1) != 0) return false;
  const char *p = json + sizeof head - 1;
  if (!hex16(p) || p[LB_HOST_LEN] != '"') return false;
  memcpy(out->host, p, LB_HOST_LEN);
  p = strstr(p, "\"panes\":[");
  if (!p) return false;
  p += 9;
  /* each pane: {"id":N,...,"exited":true|false,...}; a title is a JSON string, where a quote is \" */
  while (*p == '{') {
    if (strncmp(p, "{\"id\":", 6) != 0) return false;
    char *end;
    unsigned long id = strtoul(p + 6, &end, 10);
    if (end == p + 6 || id == 0 || id > 0xFFFFFFFFul) return false;
    const char *ex = strstr(end, "\"exited\":");
    if (!ex) return false;
    bool exited = !strncmp(ex + 9, "true", 4);
    if (!exited && strncmp(ex + 9, "false", 5) != 0) return false;
    /* skip to the end of this object, over the title string */
    const char *t = strstr(ex, "\"title\":\"");
    if (!t) return false;
    t += 9;
    while (*t && *t != '"') t += *t == '\\' && t[1] ? 2 : 1;
    if (*t != '"' || t[1] != '}') return false;
    p = t + 2;
    if (!exited) {
      if (out->count == LB_MAX_LIVE) return false;
      memcpy(out->pane[out->count].host, out->host, LB_HOST_LEN + 1);
      out->pane[out->count++].pane = (uint32_t)id;
    }
    if (*p == ',') p++;
  }
  if (strcmp(p, "]}") != 0 && strcmp(p, "]}\n") != 0 && strcmp(p, "]}\r\n") != 0) return false;
  out->known = out->berth_up = true;
  return true;
}
