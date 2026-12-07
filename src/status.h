/* status.h - program status records (OSC 7501). Pure C, no Windows, unit tested.
 *
 * libghostty-vt parses the escape sequence; keeping the records and deciding what
 * they mean for the UI is the terminal's job, and that is what lives here.
 * Semantics follow the handoff's PROTOCOL.md section 2. */
#ifndef BERTH_STATUS_H
#define BERTH_STATUS_H

#include <stdbool.h>
#include <stddef.h>

#define STATUS_MAX_RECORDS 32

/* Ordered by how much the user should care: a higher value wins when summarising. */
typedef enum { ST_NONE, ST_IDLE, ST_DONE, ST_WORKING, ST_ERROR, ST_BLOCKED } StatusState;
typedef enum { SK_NONE, SK_PERMISSION, SK_QUESTION, SK_AUTH } StatusKind;

typedef struct {
  char id[128];  /* "" is the root record; children are "parent/child" */
  StatusState state;
  StatusKind kind;
  int progress;  /* 0..100, or -1 */
  char app[64];
  char title[128];
  char msg[256];
} StatusRecord;

typedef struct {
  StatusRecord rec[STATUS_MAX_RECORDS];
  int count;
  bool unseen;   /* something needs attention and the user has not looked yet */
} StatusSet;

typedef struct { const char *p; size_t n; } StatusStr;

typedef struct {
  StatusState state;  /* ST_NONE means "clear" */
  StatusKind kind;
  int progress;
  StatusStr id, app, title, msg;
} StatusReport;

void status_apply(StatusSet *s, const StatusReport *r);
/* A new shell prompt or process exit: work in flight is over, results remain. */
void status_end_of_program(StatusSet *s);
void status_seen(StatusSet *s);
/* The most important record, or NULL when there are none. */
const StatusRecord *status_top(const StatusSet *s);
const char *status_name(StatusState st);

#endif
