/* agents.h - which agents `lb run` can start, and the command line of each (design/tasks.md).
 *
 * A text file, one agent a line:  name = program arg arg "an arg with spaces"
 * {prompt} and {task} in an argument are replaced. `default = name` says which one `lb run` uses without --agent.
 * The task's own text is never part of a command line: the prompt only says to run `lb show`, so a title
 * or a brief cannot become a command, not even through cmd.exe.
 *
 * Thread: any.  Locks: none.
 * Owns: nothing. */
#ifndef BERTH_AGENTS_H
#define BERTH_AGENTS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AGENTS_MAX 12
#define AGENT_ARGS 12
#define AGENT_NAME 24
#define AGENT_ARG_LEN 160
#define AGENT_EXPANDED 640
#define AGENTS_FILE_MAX 16000 /* bytes; the board and lb read the same limit */

typedef struct {
  char name[AGENT_NAME];
  char arg[AGENT_ARGS][AGENT_ARG_LEN];
  int n; /* the program and its arguments */
} Agent;

typedef struct {
  Agent a[AGENTS_MAX];
  int n;
  char def[AGENT_NAME];
} Agents;

/* claude, and nothing else. */
void agents_defaults(Agents *out);
/* Adds what the text says to what is in `out` (a name that is there again is replaced). Returns 0, or the number of
 * the first line that is wrong, with the reason in err. */
int agents_parse(const char *text, Agents *out, char *err, size_t err_cap);
/* The same file format for any list of named command lines (checks.txt): nothing is built in, and `default` is an
 * entry like the others (for checks, the words after it are check names). Returns 0 or the line that is wrong. */
int agents_parse_set(const char *text, Agents *out, char *err, size_t err_cap);
/* name NULL or "": the default. NULL if there is none like that. */
const Agent *agents_find(const Agents *a, const char *name);
/* The words of the command line for task id. store holds them; argv points into it. Returns how many, or -1 if a word
 * does not fit once {prompt} is in it. */
int agents_expand(const Agent *a, int64_t id, char store[AGENT_ARGS][AGENT_EXPANDED], const char *argv[AGENT_ARGS]);
/* The sentence an agent is started with. */
void agents_prompt(int64_t id, char *out, size_t cap);

#endif
