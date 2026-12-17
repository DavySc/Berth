/* libFuzzer target for the conformance table reader. What parses must format
 * back to text that parses the same, and the format must stay put.
 *   cl /fsanitize=fuzzer /fsanitize=address tests\fuzz_conformance.c src\conformance.c */
#include "../src/conformance.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static Conformance a, b;         /* too big to live on the stack */
static char one[64 * 1024], two[64 * 1024];

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  char err[128];
  if (!size) return 0;
  if (data[size - 1] != '\n') return 0; /* the reader wants whole lines; a last
                                           * partial one is refused anyway */
  if (!conformance_parse((const char *)data, size, &a, err, sizeof err)) return 0;
  size_t n = conformance_format(&a, one, sizeof one);
  if (!n) return 0; /* longer than the buffer: not the reader's fault */
  if (!conformance_parse(one, n, &b, err, sizeof err)) abort(); /* canonical text must parse */
  size_t m = conformance_format(&b, two, sizeof two);
  if (m != n || memcmp(one, two, n)) abort(); /* and stay put */
  return 0;
}
