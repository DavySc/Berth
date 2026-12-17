/* test_resume.c - OSC 7577: the hash, the grammar, and what a report may ask.
 *
 * Pure, the same as the modules it checks. The SHA-256 section pins the
 * algorithm with FIPS 180 test vectors; the rest of the file grows with the
 * feature: the 7577 grammar, the signature check, and the saved-session file.
 *
 * Usage:  test_resume */
#include "../src/sha256.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

/* ------------------------------------------------------------------ sha256 */
static void text_is(const char *s, const char *want) {
  char got[SHA256_HEX];
  sha256_hex(s, strlen(s), got);
  if (strcmp(got, want)) {
    failures++;
    printf("FAIL sha256(%s): want %s, got %s\n", s, want, got);
  }
  checks++;
}

static void sha256_vectors(void) {
  /* The FIPS 180-2 test vectors */
  text_is("", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  text_is("abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  text_is("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
  /* an input that spans block boundaries, verified against an independent
   * implementation (python hashlib) */
  text_is("abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnop",
          "748e6269746e7943df5da301f35ddbfc84deec5eb6c7b5a05d4257a800534d86");
  /* a million a's, fed in one go and in odd-sized pieces */
  static uint8_t million[1000000];
  memset(million, 'a', sizeof million);
  char million_hex[SHA256_HEX];
  sha256_hex(million, sizeof million, million_hex);
  CHECK(!strcmp(million_hex, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
  for (size_t piece = 1; piece < 300; piece += 7) {
    Sha256 s;
    sha256_init(&s);
    for (size_t at = 0; at < sizeof million; at += piece)
      sha256_put(&s, million + at, piece < sizeof million - at ? piece : sizeof million - at);
    uint8_t d[SHA256_BYTES], one[SHA256_BYTES];
    sha256_end(&s, d);
    sha256(million, sizeof million, one);
    CHECK(memcmp(d, one, SHA256_BYTES) == 0);
  }
  /* NULL with no length is the empty string */
  uint8_t n[SHA256_BYTES], e[SHA256_BYTES];
  sha256(NULL, 0, n);
  sha256("", 0, e);
  CHECK(memcmp(n, e, SHA256_BYTES) == 0);
  /* every length across the block boundary, streaming and one-shot agree */
  static uint8_t buf[1000];
  for (size_t i = 0; i < sizeof buf; i++) buf[i] = (uint8_t)(i * 31 + i / 7);
  for (size_t len = 0; len <= sizeof buf; len += 13) {
    uint8_t one[SHA256_BYTES], two[SHA256_BYTES];
    sha256(buf, len, one);
    Sha256 s;
    sha256_init(&s);
    size_t at = 0;
    while (at < len) {
      size_t take = (len - at) % 5 + 1;
      if (take > len - at) take = len - at;
      sha256_put(&s, buf + at, take);
      at += take;
    }
    sha256_end(&s, two);
    CHECK(memcmp(one, two, SHA256_BYTES) == 0);
  }
}

int main(void) {
  sha256_vectors();
  printf("resume: %d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
