/* libFuzzer target for the OSC 7577 report parser. The bytes are a program's,
 * so nothing about them is trusted: what is accepted must carry its own
 * signature and hold its shape, and no one-bit change of an accepted body can
 * be accepted too.
 *   cl /fsanitize=fuzzer /fsanitize=address tests\fuzz_resume.c src\resume.c src\sha256.c */
#include "../src/resume.h"
#include "../src/sha256.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static ResumeReport r; /* too big to live on the stack */
static uint8_t flip[8192];
static const char TOKEN[] = "fuzz-token-0123456789abcdef"; /* 27 characters */

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  if (!size || size > 4096) return 0;
  char err[64];
  if (resume_parse((const char *)data, size, TOKEN, &r, err, sizeof err) != RESUME_ACCEPTED) return 0;
  /* the shape of what is accepted */
  if (!resume_mac_ok((const char *)data, size, TOKEN)) abort();
  if (r.argc < 1 || r.argc > RESUME_MAX_ARGV) abort();
  if (!r.argv[0][0]) abort();
  if (r.clear && r.argc) abort();
  if (r.has_cwd && !r.cwd[0]) abort();
  for (int i = 0; i < r.argc; i++)
    if (strlen(r.argv[i]) > RESUME_MAX_ELEMENT) abort();
  if (strlen(r.cwd) > RESUME_MAX_CWD) abort();
  /* no one-bit change of a signed report is still signed */
  for (int k = 0; k + 1 < (int)size; k += 5) {
    size_t bit = ((size_t)data[k] << 8 | data[k + 1]) % (size * 8);
    memcpy(flip, data, size);
    flip[bit / 8] ^= (uint8_t)(1u << (bit % 8));
    ResumeReport again;
    if (resume_parse((const char *)flip, size, TOKEN, &again, NULL, 0) == RESUME_ACCEPTED) abort();
  }
  return 0;
}
