/* resume.h - the OSC 7577 Program Resume Protocol: what a program reports
 * about itself so the terminal can start it again after a restart. The
 * protocol is Superlogical's (rex docs, build/program-resume); the bytes are a
 * program's choice, so none of them are trusted: the signature is checked
 * before anything else is decoded, and every other rule is written here.
 *
 * The report's shape. Everything after "7577;" up to the terminator:
 *
 *   body := pair (":" pair)* ":mac=" <64 lowercase hex>
 *   pair := key "=" value          key: [a-z]+
 *   value: [A-Za-z0-9_.,+/=-]*      (no ":" and no ";", so no escaping)
 *
 * pid and time are required and are plain numbers with no leading zero;
 * exactly one of argv (base64 elements joined by ",", at least one, the first
 * a bare name or an absolute path) and clear (=1) is present; cwd is base64 of
 * an absolute path; need names the optional keys the program relies on. The
 * mac is SHA-256 of the body before ":mac=" plus ":" plus the pane's token,
 * and must be the last key. A body of just "?" is reserved and ignored.
 *
 * Thread: one at a time; the report being built lives in shared scratch.
 * Locks: none.  Owns: nothing; borrows the bytes and the token, and fills the
 * report the caller owns. */
/* Pure C, no Windows; unit tested and fuzzed: the bytes are a program's. */
#ifndef BERTH_RESUME_H
#define BERTH_RESUME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The protocol's numbers, kept generous where it only says "at least". */
#define RESUME_MAX_ARGV 64         /* elements: the spec requires 64 at least */
#define RESUME_MAX_ELEMENT 512      /* decoded bytes of one argv element */
#define RESUME_MAX_CWD 1024        /* decoded bytes of cwd */
#define RESUME_TOKEN_MIN 22        /* the token, characters */
#define RESUME_TOKEN_MAX 64
#define RESUME_MAC_HEX 64          /* the signature, hexadecimal digits */
#define RESUME_TIME_WINDOW 60      /* seconds either side, the spec's SHOULD */

/* What one accepted report says, as the host keeps it for a restart. */
typedef struct {
  uint32_t pid;
  uint64_t time;       /* seconds since the epoch */
  int argc;
  char argv[RESUME_MAX_ARGV][RESUME_MAX_ELEMENT + 1];
  bool has_cwd;
  char cwd[RESUME_MAX_CWD + 1];
} ResumeRecord;

/* What a report's bytes mean. Only ACCEPTED changes a record: a wrong
 * signature or a wrong clock must leave everything untouched, and the
 * reserved "?" is ignored too. REJECTED is the shape being wrong; IGNORED is
 * the report not counting at all. */
typedef enum { RESUME_REJECTED, RESUME_ACCEPTED, RESUME_IGNORED } ResumeVerdict;

typedef struct {
  uint32_t pid;        /* the owning process, not necessarily the reporter */
  uint64_t time;       /* seconds since the Unix epoch */
  bool clear;          /* remove the record instead of setting one */
  bool has_cwd;
  int argc;
  char argv[RESUME_MAX_ARGV][RESUME_MAX_ELEMENT + 1]; /* decoded, terminated */
  char cwd[RESUME_MAX_CWD + 1];
} ResumeReport;

#define RESUME_RECORD_BYTES (sizeof(ResumeRecord))

/* The signature alone: SHA-256 of the body before the final ":mac=" plus one
 * ":" plus the token. This is checked before any other part is decoded, as
 * the protocol says, so nothing unverified is ever parsed. token is the pane's
 * own, 22..64 characters. */
bool resume_mac_ok(const char *body, size_t len, const char *token);

/* One report, whole. body is the OSC content after "7577;"; the grammar
 * above. On RESUME_ACCEPTED, *out holds the decoded report. On any other
 * verdict *out is untouched and err says what was wrong (if err_cap).
 * A NULL token, or one outside 22..64 characters, rejects: the terminal is
 * not offering resume to that pane. */
ResumeVerdict resume_parse(const char *body, size_t len, const char *token, ResumeReport *out,
                           char *err, size_t err_cap);

#endif
