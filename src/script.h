/* script.h - drive berth from a text file, for automated checks. */
#ifndef BERTH_SCRIPT_H
#define BERTH_SCRIPT_H

#include <stdbool.h>
#include <wchar.h>

bool script_load(const wchar_t *path);
/* Runs the next step if its wait is over. Returns false when finished. */
bool script_tick(void);
int script_exit_code(void);

#endif
