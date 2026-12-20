/* importer.h - bringing an issue or work item into the task log: what a link means, the command that fetches it
 * (the person's own gh or az, so Berth holds no token), and what its answer says (design/tasks.md).
 *
 * The link is checked letter by letter before it goes anywhere near a command line: only the characters of a real
 * owner, repository or organization are allowed, so nothing in it can act as a shell word, not even for a .cmd.
 * What the issue says is untrusted text: it ends up in the task's brief, marked as such.
 *
 * Thread: any.  Locks: none.
 * Owns: nothing. */
#ifndef BERTH_IMPORTER_H
#define BERTH_IMPORTER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { SRC_GITHUB_ISSUE, SRC_GITHUB_PR, SRC_ADO } SourceKind;

typedef struct {
  SourceKind kind;
  char key[240];  /* the same issue always gives the same key: github:owner/repo#12, ado:org#345 */
  char url[300];  /* normalized */
  char owner[100], repo[100]; /* GitHub; for Azure DevOps owner is the organization's address */
  int64_t num;
} Source;

/* False: not a link to an issue, pull request or work item we know. why says what was expected. */
bool import_parse_url(const char *url, Source *out, const char **why);

#define IMPORT_ARGS 12
/* The command that prints it as JSON. argv points into store. Returns how many words. */
int import_command(const Source *s, char store[IMPORT_ARGS][320], const char *argv[IMPORT_ARGS]);

#define IMPORT_TITLE 200
#define IMPORT_TEXT 4000
typedef struct {
  char title[IMPORT_TITLE + 1];
  char brief[IMPORT_TEXT + 1];  /* marked as imported, then the text, cut if it is long */
  char accept[IMPORT_TEXT + 1]; /* Azure DevOps acceptance criteria, else empty */
} Imported;

/* json: what the command printed. False: it is not what was expected (why says what). */
bool import_read(const Source *s, const char *json, Imported *out, char *why, size_t why_cap);

/* HTML (Azure DevOps descriptions) as plain text: tags gone, paragraphs and list items on lines of their own. */
void import_html_text(const char *html, char *out, size_t cap);

#endif
