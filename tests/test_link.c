/* test_link.c - the named pipe's server end: what link_listen answers.
 *
 * Built with BERTH_TESTING, which adds a switch that makes the identity lookup
 * fail the way a broken token would. Callers test the answer for NULL, so every
 * failure must be NULL; INVALID_HANDLE_VALUE would look like a usable pipe (D5).
 *
 * Needs Windows: it creates real named pipes under a name nothing else uses. */
#include "../src/link.h"
#include <stdio.h>

static int checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

int main(void) {
  wchar_t name[256];
  _snwprintf_s(name, 256, _TRUNCATE, L"\\\\.\\pipe\\berth-test-link-%lu", GetCurrentProcessId());

  /* a failed identity lookup: NULL, exactly like any other failure */
  link_test_fail_identity = true;
  HANDLE p = link_listen(name, true);
  CHECK(p == NULL);
  CHECK(p != INVALID_HANDLE_VALUE);
  link_test_fail_identity = false;

  /* the normal answer is a real handle */
  HANDLE first = link_listen(name, true);
  CHECK(first != NULL && first != INVALID_HANDLE_VALUE);

  /* first: a second first instance of the same name is refused, with NULL */
  HANDLE again = link_listen(name, true);
  CHECK(again == NULL);

  /* a later instance of the name that exists is fine */
  HANDLE later = link_listen(name, false);
  CHECK(later != NULL && later != INVALID_HANDLE_VALUE);

  if (first && first != INVALID_HANDLE_VALUE) CloseHandle(first);
  if (later && later != INVALID_HANDLE_VALUE) CloseHandle(later);
  printf("%d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
