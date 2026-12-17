/* test_resume.c - OSC 7577: the hash, the grammar, and what a report may ask.
 *
 * Pure, the same as the modules it checks. The SHA-256 section pins the
 * algorithm with FIPS 180 test vectors; the 7577 section pins the Program
 * Resume Protocol's grammar and its signature check, with one full report
 * verified against an independent implementation (python hashlib).
 *
 * Usage:  test_resume */
#include "../src/resume.h"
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

/* ------------------------------------------------------------------ 7577 */
/* The token for the fixtures; 22 characters, the protocol's minimum. */
#define TOKEN "dummy-token-replace-me"

/* A report body with its mac computed over TOKEN. */
static void signed_body(const char *body, char *out, size_t cap) {
  char mac[SHA256_HEX];
  char to_hash[4096];
  snprintf(to_hash, sizeof to_hash, "%s:%s", body, TOKEN);
  sha256_hex(to_hash, strlen(to_hash), mac);
  snprintf(out, cap, "%s:mac=%s", body, mac);
}

static ResumeReport rep;
static char why[256];

static int verdict(const char *body) {
  char whole[4096];
  signed_body(body, whole, sizeof whole);
  return resume_parse(whole, strlen(whole), TOKEN, &rep, why, sizeof why);
}

static void report(void) {
  /* the protocol's own example, from end to end: the mac is the SHA-256 of
   * "pid=74877:time=1795543200:clear=1" + ":" + the token, verified with
   * python's hashlib before it went into this test */
  {
    char whole[4096];
    signed_body("pid=74877:time=1795543200:clear=1", whole, sizeof whole);
    CHECK(resume_parse(whole, strlen(whole), TOKEN, &rep, why, sizeof why) == RESUME_ACCEPTED);
    CHECK(rep.clear && rep.pid == 74877 && rep.time == 1795543200ull && !rep.argc);
  }
  /* a full argv report, the mac likewise verified with python */
  CHECK(verdict("pid=1234:time=1700000000:argv=cG93ZXJzaGVsbA==,LW5vZXhpdA==:cwd=QzpcV29ya3NwYWNl")
        == RESUME_ACCEPTED);
  CHECK(rep.pid == 1234 && rep.time == 1700000000ull && !rep.clear && rep.argc == 2);
  CHECK(!strcmp(rep.argv[0], "powershell"));
  CHECK(!strcmp(rep.argv[1], "-noexit"));
  CHECK(rep.has_cwd && !strcmp(rep.cwd, "C:\\Workspace"));

  /* padding is optional; empty elements after the first; the first may be
   * absolute; keys berth does not know pass by */
  CHECK(verdict("pid=1:time=9:argv=cG93ZXJzaGVsbA,,LW5vZXhpdA") == RESUME_ACCEPTED);
  CHECK(rep.argc == 3 && !strcmp(rep.argv[1], "") && !strcmp(rep.argv[2], "-noexit"));
  CHECK(verdict("pid=1:time=9:argv=QzpcUHJvZ3JhbXNccmVzLmV4ZQ==:cwd=Qzpc") == RESUME_ACCEPTED);
  CHECK(verdict("pid=1:time=9:argv=Zm9v:extra=whatever") == RESUME_ACCEPTED);
  /* need: the keys berth has promised */
  CHECK(verdict("pid=1:time=9:argv=Zm9v:need=argv") == RESUME_ACCEPTED);
  CHECK(verdict("pid=1:time=9:argv=Zm9v:need=argv,cwd") == RESUME_ACCEPTED);
  CHECK(verdict("pid=1:time=9:argv=Zm9v:need=beyond") == RESUME_REJECTED);

  /* the reserved body is ignored, nothing changes */
  {
    char q[8] = "?";
    CHECK(resume_parse(q, 1, TOKEN, &rep, why, sizeof why) == RESUME_IGNORED);
  }

  /* what is rejected: the grammar */
  CHECK(verdict("time=9:argv=Zm9v") == RESUME_REJECTED);              /* no pid */
  CHECK(verdict("pid=1:argv=Zm9v") == RESUME_REJECTED);               /* no time */
  CHECK(verdict("pid=01:time=9:argv=Zm9v") == RESUME_REJECTED);       /* leading zero */
  CHECK(verdict("pid=0:time=9:argv=Zm9v") == RESUME_REJECTED);       /* pid from one */
  CHECK(verdict("pid=1:time=9:argv=Zm9v:clear=1") == RESUME_REJECTED);/* both */
  CHECK(verdict("pid=1:time=9") == RESUME_REJECTED);                  /* neither */
  CHECK(verdict("pid=1:time=9:argv=Zm9v:clear=2") == RESUME_REJECTED);/* clear not 1 */
  CHECK(verdict("pid=1:time=9:argv=Zm9v:pid=2") == RESUME_REJECTED); /* twice */
  CHECK(verdict("pid=1:time=9:argv=") == RESUME_REJECTED);           /* first empty */
  CHECK(verdict("pid=1:time=9:argv=LnB5:extra=a:b") == RESUME_REJECTED); /* ':' in a value */
  CHECK(verdict("pid=1:time=9:argv=LnB5;a=1") == RESUME_REJECTED);    /* ';' in a value */
  CHECK(verdict("Pid=1:time=9:argv=Zm9v") == RESUME_REJECTED);        /* key not a..z */
  CHECK(verdict("pid=1:time=9:argv=Zm9v:mac=1") == RESUME_REJECTED);  /* mac in a pair */
  CHECK(verdict("pid=1:time=9:argv=Llxtb2QuZXhl") == RESUME_REJECTED); /* a relative path */
  CHECK(verdict("pid=1:time=9:argv=Zm9v:cwd=cmVs") == RESUME_REJECTED);/* cwd relative */
  CHECK(verdict("pid=1:time=9:argv=Zm9v:cwd=gA==") == RESUME_REJECTED);/* cwd not text: 0x80 */

  /* bad base64 in every shape */
  CHECK(verdict("pid=1:time=9:argv=Zm9v-Q") == RESUME_REJECTED);
  CHECK(verdict("pid=1:time=9:argv=Zm9vZ") == RESUME_REJECTED);       /* one six-bit group left */
  CHECK(verdict("pid=1:time=9:argv=Zm9v=Zm9v") == RESUME_REJECTED);   /* data after padding */
  CHECK(verdict("pid=1:time=9:argv=Zm9vQ=") == RESUME_REJECTED);      /* one '=' fills a whole group */
  CHECK(verdict("pid=1:time=9:argv=Zm9vQ==") == RESUME_REJECTED);      /* two '=' over a full group */
  CHECK(verdict("pid=1:time=9:clear=1:cwd=gA==") == RESUME_REJECTED); /* forbidden characters */

  /* argv beyond the protocol's element count */
  {
    char body[4096];
    strcpy(body, "pid=1:time=9:argv=");
    for (int i = 0; i <= RESUME_MAX_ARGV; i++) {
      if (i) strcat(body, ",");
      strcat(body, "YQ=="); /* "a" */
    }
    CHECK(verdict(body) == RESUME_REJECTED);
  }

  /* the signature: checked before anything else, and a failure is ignored */
  {
    char whole[4096];
    signed_body("pid=74877:time=1795543200:clear=1", whole, sizeof whole);
    whole[strlen(whole) - 1] = '0'; /* the last hex digit of the mac */
    CHECK(resume_parse(whole, strlen(whole), TOKEN, &rep, why, sizeof why) == RESUME_IGNORED);
  }
  CHECK(verdict("pid=1:time=9:argv=Zm9v:mac=zz") == RESUME_REJECTED); /* mac in a pair: grammar */
  {
    /* unsigned, no mac where it belongs: the report does not count at all */
    static const char *dead[] = {
      "pid=1:time=9:argv=Zm9v:mac=zz",
      "pid=1:time=9:argv=Zm9v:cwd=Qzpc:mac=short",
      "pid=1:time=9:argv=Zm9v",
    };
    for (size_t t = 0; t < sizeof dead / sizeof dead[0]; t++) {
      CHECK(resume_parse(dead[t], strlen(dead[t]), TOKEN, &rep, why, sizeof why) == RESUME_IGNORED);
    }
  }

  /* the token: this pane is not offering resume */
  {
    char whole[4096];
    signed_body("pid=1:time=9:argv=Zm9v", whole, sizeof whole);
    CHECK(resume_parse(whole, strlen(whole), NULL, &rep, why, sizeof why) == RESUME_REJECTED);
    CHECK(resume_parse(whole, strlen(whole), "short", &rep, why, sizeof why) == RESUME_REJECTED);
    char long_one[RESUME_TOKEN_MAX + 2];
    memset(long_one, 'x', sizeof long_one - 1);
    long_one[sizeof long_one - 1] = 0;
    CHECK(resume_parse(whole, strlen(whole), long_one, &rep, why, sizeof why) == RESUME_REJECTED);
  }

  /* the mac check alone agrees with the whole parse */
  {
    char whole[4096];
    signed_body("pid=1:time=9:argv=Zm9v", whole, sizeof whole);
    CHECK(resume_mac_ok(whole, strlen(whole), TOKEN));
    whole[3] ^= 1; /* pid=2: the mac no longer covers these bytes */
    CHECK(!resume_mac_ok(whole, strlen(whole), TOKEN));
  }

  /* every single-bit flip in a valid report: rejected or ignored, never
   * accepted, and the parse never runs off */
  {
    static char whole[4096];
    static uint8_t bits[8192];
    signed_body("pid=1234:time=1700000000:argv=cG93ZXJzaGVsbA==,LW5vZXhpdA==:cwd=QzpcV29ya3NwYWNl",
                whole, sizeof whole);
    size_t n = strlen(whole);
    CHECK(n < sizeof bits);
    for (size_t i = 0; i < n; i++)
      for (int b = 0; b < 8; b++) {
        memcpy(bits, whole, n);
        bits[i] ^= (uint8_t)1 << b;
        ResumeReport r2;
        char w2[64];
        ResumeVerdict v = resume_parse((const char *)bits, n, TOKEN, &r2, w2, sizeof w2);
        if (v == RESUME_ACCEPTED) {
          failures++;
          printf("FAIL a flip at %llu bit %d was accepted\n", (unsigned long long)i, b);
        }
        checks++;
      }
  }
}

int main(void) {
  sha256_vectors();
  report();
  printf("resume: %d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
