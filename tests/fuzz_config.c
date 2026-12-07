/* libFuzzer target for the one parser berth owns: the settings file. */
#include "../src/settings.h"
#include <stdint.h>
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  Settings s;
  static char out[16384];
  settings_defaults(&s);
  settings_parse(&s, (const char *)data, size);
  if (!settings_format(&s, out, sizeof out)) abort();
  return 0;
}
