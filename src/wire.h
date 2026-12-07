/* wire.h - the messages between a window and the session host. Pure C, no
 * Windows; unit tested and fuzzed.
 *
 * Framing is the handoff's PROTOCOL.md: u8 type | u32be length | payload.
 * Unlike the prototype, control messages are small fixed binary layouts rather
 * than JSON: both ends are the same program, so there is no JSON parser to own. */
#ifndef BERTH_WIRE_H
#define BERTH_WIRE_H

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "status.h"

/* Bump when a message changes. A host keeps running after you rebuild, so a
 * window must be able to tell it is talking to an old one; for that, HELLO and
 * WELCOME themselves must never change. Snapshots also depend on the
 * libghostty-vt version: bump with that too. */
#define WIRE_PROTOCOL 2u

#define WIRE_HEADER 5
#define WIRE_MAX_TO_HOST (2u * 1024u * 1024u)
#define WIRE_MAX_TO_VIEW (512u * 1024u * 1024u) /* a snapshot with its scrollback */
#define WIRE_INPUT_CHUNK (256u * 1024u)
#define WIRE_MAX_CMDLINE 1023 /* UTF-16 units */
#define WIRE_MAX_FOLDER 1023  /* bytes of UTF-8 */
#define WIRE_MAX_PAYLOAD_FIXED 32
/* An encoded PaneState: title, three bytes, then every record with its four
 * strings each behind a length byte. */
#define WIRE_MAX_STATE (2 + 2 * 255 + 3 + STATUS_MAX_RECORDS * (3 + 4 + 127 + 63 + 127 + 255))

enum {
  /* window -> host */
  MSG_HELLO = 'H',   /* protocol, purpose */
  MSG_CONFIG = 'C',  /* data: settings file text */
  MSG_NEW = 'N',     /* id, size, folder length; data: the folder to start in
                      * (UTF-8, may be empty), then the command line (UTF-16LE) */
  MSG_INPUT = 'I',   /* id; data: bytes for the program */
  MSG_RESIZE = 'R',  /* id, size: a request; MSG_RESIZED answers it */
  MSG_KILL = 'K',    /* id */
  MSG_LAYOUT = 'L',  /* data: workspace text (also host -> window) */
  MSG_BUSY = 'B',    /* how many panes are running something? */
  MSG_SHUTDOWN = 'X',
  /* host -> window */
  MSG_WELCOME = 'W', /* protocol, welcome status, next free pane id */
  MSG_PANE = 'A',    /* id, size, exited, exit code; data: encoded PaneState */
  MSG_SNAPSHOT = 'S',/* id; data: libghostty snapshot of the pane just named */
  MSG_END = 'E',     /* everything that existed has been sent */
  MSG_DATA = 'D',    /* id; data: program output */
  MSG_RESIZED = 'Z', /* id, size: the terminal changed size here in the output */
  MSG_EXITED = 'Q',  /* id, exit code */
  MSG_FAILED = 'F',  /* id: the command could not be started */
  MSG_BUSY_REPLY = 'b' /* count */
};

enum { HELLO_ATTACH, HELLO_SHUTDOWN };
enum { WELCOME_OK, WELCOME_TAKEN, WELCOME_WRONG_VERSION };

typedef struct {
  uint8_t type;
  uint32_t id;       /* pane */
  uint32_t protocol; /* hello, welcome */
  uint32_t value;    /* hello purpose, welcome status, exit code, busy count */
  uint32_t next_id;  /* welcome */
  uint16_t cols, rows, cell_w, cell_h;
  uint16_t folder_len; /* new: how much of data is the folder */
  uint8_t exited;    /* pane */
  const uint8_t *data;
  size_t len;
} WireMsg;

/* What a pane knows besides its terminal. */
typedef struct {
  uint16_t title[256]; /* UTF-16, terminated */
  int32_t progress;    /* OSC 9;4: -1 none, 101 indeterminate */
  StatusSet status;
} PaneState;

void wire_header(uint8_t out[WIRE_HEADER], uint8_t type, uint32_t len);
void wire_read_header(const uint8_t in[WIRE_HEADER], uint8_t *type, uint32_t *len);
/* Writes the fixed part of a message; data (if any) follows it on the wire. */
size_t wire_fixed(const WireMsg *m, uint8_t out[WIRE_MAX_PAYLOAD_FIXED]);
/* False if the payload is malformed for its type. m->data points into p. */
bool wire_parse(uint8_t type, const uint8_t *p, size_t n, WireMsg *m);
/* A PaneState as the data of a MSG_PANE, field by field, so that the two ends
 * need not agree on how a compiler lays it out. */
size_t wire_state_put(const PaneState *s, uint8_t out[WIRE_MAX_STATE]);
/* False if it is not exactly one well formed state. */
bool wire_state(const uint8_t *p, size_t n, PaneState *out);

#endif
