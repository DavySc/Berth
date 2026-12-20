/* wire.h - the messages between a window and the session host. Pure C, no
 * Windows; unit tested and fuzzed.
 *
 * Framing is the handoff's PROTOCOL.md: u8 type | u32be length | payload.
 * Unlike the prototype, control messages are small fixed binary layouts rather
 * than JSON: both ends are the same program, so there is no JSON parser to own.
 *
 * Thread: any; no state.  Locks: none.  Owns: nothing. */
#ifndef BERTH_WIRE_H
#define BERTH_WIRE_H

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "limits.h"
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
/* An encoded PaneMeta: title, three bytes, then every record with its four
 * strings each behind a length byte. */
/* The control messages (see "Control" below). */
#define WIRE_CTL_CHUNK (256u * 1024u)                    /* one MSG_CTL_DATA */
#define WIRE_CTL_SEND_MAX (WIRE_MAX_TO_HOST - 8u)        /* tag, id, then the bytes */
#define WIRE_CTL_TITLE_MAX 768                           /* UTF-8; 255 UTF-16 units at 3 bytes */
#define WIRE_CTL_PANE_MAX (4 + 2 + 2 + 1 + 4 + 1 + 1 + 2 + WIRE_CTL_TITLE_MAX)
#define WIRE_MAX_CTL_LIST (2 + MAX_PANES * WIRE_CTL_PANE_MAX)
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
  MSG_PANE = 'A',    /* id, size, exited, exit code; data: encoded PaneMeta */
  MSG_SNAPSHOT = 'S',/* id; data: libghostty snapshot of the pane just named */
  MSG_END = 'E',     /* everything that existed has been sent */
  MSG_DATA = 'D',    /* id; data: program output */
  MSG_RESIZED = 'Z', /* id, size: the terminal changed size here in the output */
  MSG_EXITED = 'Q',  /* id, exit code */
  MSG_FAILED = 'F',  /* id: the command could not be started */
  MSG_BUSY_REPLY = 'b' /* count */
};

enum { HELLO_ATTACH, HELLO_SHUTDOWN, HELLO_CONTROL };
enum { WELCOME_OK, WELCOME_TAKEN, WELCOME_WRONG_VERSION, WELCOME_REFUSED, WELCOME_FULL };

typedef struct {
  uint8_t type;
  uint32_t id;       /* pane */
  uint32_t protocol; /* hello, welcome */
  uint32_t value;    /* hello purpose, welcome status, exit code, busy count */
  uint32_t next_id;  /* welcome */
  uint16_t cols, rows, cell_w, cell_h;
  uint16_t folder_len; /* new: how much of data is the folder */
  uint8_t exited;    /* pane */
  uint32_t tag;      /* control: ties a reply to its request */
  uint64_t revision; /* control: counts changes to the set of panes */
  uint64_t host;     /* control: which host process answered (listed); never 0 */
  uint32_t arg;      /* control: a number the type defines (timeout, key code, mask, length) */
  uint8_t kind, flags; /* control: a small enumeration, a few bits */
  const uint8_t *data;
  size_t len;
} WireMsg;

void wire_header(uint8_t out[WIRE_HEADER], uint8_t type, uint32_t len);
void wire_read_header(const uint8_t in[WIRE_HEADER], uint8_t *type, uint32_t *len);
/* Writes the fixed part of a message; data (if any) follows it on the wire. */
size_t wire_fixed(const WireMsg *m, uint8_t out[WIRE_MAX_PAYLOAD_FIXED]);
/* False if the payload is malformed for its type. m->data points into p. */
bool wire_parse(uint8_t type, const uint8_t *p, size_t n, WireMsg *m);
/* A PaneMeta as the data of a MSG_PANE, field by field, so that the two ends
 * need not agree on how a compiler lays it out. */
size_t wire_state_put(const PaneMeta *s, uint8_t out[WIRE_MAX_STATE]);
/* False if it is not exactly one well formed state. */
bool wire_state(const uint8_t *p, size_t n, PaneMeta *out);

/* ------------------------------------------------------------------ Control
 * What a program other than the window may ask of the host (design/rex-lessons.md,
 * design/control-plan.md). A control connection says MSG_HELLO with purpose
 * HELLO_CONTROL; the version it speaks and whether the host accepts it are the host's
 * business, not decided here. A host built before this treats an unknown purpose as an
 * attach, so a control client needs a way to tell such a host apart (step 2). This file only says what the messages look like.
 *
 * Every request carries a tag the reply echoes, so replies and events can
 * interleave. A host built before these existed hangs up on them (they do not
 * parse), and a current host does the same to a window that sends one: see
 * wire_is_control. */
enum {
  /* control -> host */
  MSG_CTL_LIST = 'l',    /* tag */
  MSG_CTL_CAPTURE = 'c', /* tag, id, kind: CTLCAP_*, flags: CTLCAPF_*, arg: most lines (0: all) */
  MSG_CTL_SEND = 's',    /* tag, id; data: bytes for the program, 1..WIRE_CTL_SEND_MAX */
  MSG_CTL_KEY = 'y',     /* tag, id, arg: key code, flags: CTLMOD_*, kind: CTLKEY_* */
  MSG_CTL_PASTE = 'p',   /* tag, id; data: text, bracketed or not as the pane's modes say */
  MSG_CTL_WAIT = 'w',    /* tag, id, arg: timeout in ms (0: no limit) */
  MSG_CTL_KILL = 'k',    /* tag, id */
  MSG_CTL_WATCH = 'u',   /* tag, arg: mask of 1 << CTLEV_* */
  MSG_CTL_UNWATCH = 'n', /* tag */
  /* host -> control */
  MSG_CTL_LISTED = 'm',  /* tag, revision, host; data: panes, see wire_ctl_panes_put */
  MSG_CTL_DATA = 'd',    /* tag; data: 1..WIRE_CTL_CHUNK bytes of a capture */
  MSG_CTL_DATA_END = 'e',/* tag, arg: bytes in all */
  MSG_CTL_WAITED = 'x',  /* tag, id, kind: CTLWAIT_*, value: exit code (CTLWAIT_EXITED only) */
  MSG_CTL_EVENT = 'j',   /* revision (1 or more), kind: CTLEV_*, id, value */
  MSG_CTL_RESULT = 'r'   /* tag, kind: CTL_* */
};

/* The formats of a capture. The host does text; VT and HTML are numbered so that a later host
 * can add them without changing the wire, and are answered CTL_UNSUPPORTED until then. */
enum { CTLCAP_TEXT, CTLCAP_VT, CTLCAP_HTML };
enum { CTLCAPF_TRIM = 1, CTLCAPF_SCROLLBACK = 2 }; /* drop trailing blanks; include what scrolled off */
enum { CTLKEY_PRESS, CTLKEY_REPEAT, CTLKEY_RELEASE };
enum { CTLMOD_SHIFT = 1, CTLMOD_ALT = 2, CTLMOD_CTRL = 4, CTLMOD_SUPER = 8 };
/* What a control client says in HELLO.protocol, and a host answers in WELCOME.protocol (its highest)
 * and WELCOME.next_id (its lowest). Never equal to WIRE_PROTOCOL: a host built before control
 * existed answers an unknown purpose with a window's rules, and a different protocol number makes
 * it say WELCOME_WRONG_VERSION and hang up instead of treating the client as a window. */
#define WIRE_CTL_PROTOCOL_MIN 0x43540002u /* 2: MSG_CTL_LISTED carries the host's id */
#define WIRE_CTL_PROTOCOL_MAX 0x43540002u

enum { CTLWAIT_EXITED, CTLWAIT_TIMEOUT, CTLWAIT_GONE };
/* The numbers are on the wire: add at the end only. */
enum { CTLEV_ADDED, CTLEV_REMOVED, CTLEV_EXITED, CTLEV_TITLE, CTLEV_STATUS, CTLEV_COUNT };
enum {
  CTL_OK,
  CTL_NO_PANE,
  CTL_TOO_BIG,
  CTL_BUSY,
  CTL_REFUSED,
  CTL_LIMIT,
  CTL_BAD, /* well formed, but not something the host can do (a key it does not know) */
  CTL_UNSUPPORTED,
  CTL_STATUS_COUNT
};

/* One pane as MSG_CTL_LISTED reports it. */
typedef struct {
  uint32_t id;
  uint16_t cols, rows;
  bool exited, busy;
  uint32_t exit_code;
  uint8_t status; /* the StatusState that wins among the pane's records, 0 for none */
  char title[WIRE_CTL_TITLE_MAX + 1]; /* UTF-8 */
} CtlPane;

/* True for the messages above: only a control connection may send them. */
bool wire_is_control(uint8_t type);
/* The data of a MSG_CTL_LISTED: u16 count, then each pane field by field. Returns
 * the length, or 0 if there are too many panes, a title is too long or not UTF-8,
 * a size is out of range or a status does not exist: nothing is written that the parser refuses. */
size_t wire_ctl_panes_put(const CtlPane *p, size_t count, uint8_t out[WIRE_MAX_CTL_LIST]);
/* False unless exactly that: at most `cap` panes and nothing left over. */
bool wire_ctl_panes(const uint8_t *p, size_t n, CtlPane *out, size_t cap, size_t *count);

#endif
