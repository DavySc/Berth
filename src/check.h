/* check.h - assertions that stay in release builds.
 *
 * ASSERT is for things that cannot happen unless berth itself is wrong: a broken
 * invariant, a lock not held, an index out of range. Carrying on would corrupt
 * state and fail somewhere unrelated, so the process stops where it noticed.
 *
 * It is not for things that can happen: a failed allocation or system call, or
 * bad bytes from a program, a file or the pipe. Those are handled where they
 * occur, and the session carries on.
 *
 * The condition is always evaluated, so it must have no side effects that the
 * program relies on.
 *
 * Thread: any.  Locks: none.  Owns: nothing. */
#ifndef BERTH_CHECK_H
#define BERTH_CHECK_H

#include <assert.h> /* static_assert, for what the compiler can check */
#include <intrin.h>
#include <stdio.h>

#define CHECK_STR2(x) #x
#define CHECK_STR(x) CHECK_STR2(x)

/* __fastfail ends the process at once, running no handlers on corrupt state;
 * Windows Error Reporting records the address, which the .pdb resolves. */
#define ASSERT(x)                                                                    \
  do {                                                                               \
    if (!(x)) {                                                                      \
      fputs(__FILE__ ":" CHECK_STR(__LINE__) ": invariant broken: " #x "\n", stderr); \
      __fastfail(7 /* FAST_FAIL_FATAL_APP_EXIT */);                                  \
    }                                                                                \
  } while (0)

#endif
