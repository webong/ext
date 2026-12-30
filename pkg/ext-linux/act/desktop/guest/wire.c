#include "guest.h"

#include <stdio.h>
#include <string.h>

const char *const wire_events[5] = {"window-opened", "window-closed", "window-moved", "window-focused", "damage"};

void handle_write(char out[HANDLE_SIZE], uint64_t prefix, unsigned kind, uint64_t id) {
  snprintf(out, HANDLE_SIZE, "%08x-%04x-%04x-%04x-%012llx", (unsigned)(prefix >> 32), (unsigned)(prefix >> 16) & 0xffff,
           (unsigned)prefix & 0xffff, kind & 0xffff, (unsigned long long)id & 0xffffffffffffull);
}

bool handle_read(const char *text, uint64_t *prefix, unsigned *kind, uint64_t *id) {
  uint64_t half[2] = {0, 0};
  int digits = 0;
  if (!text || strlen(text) != 36) return false;
  for (int i = 0; i < 36; i++) {
    char c = text[i];
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (c != '-') return false;
      continue;
    }
    int value = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
    if (value < 0) return false;
    half[digits / 16] = half[digits / 16] << 4 | (unsigned)value;
    digits++;
  }
  *prefix = half[0];
  *kind = (unsigned)(half[1] >> 48);
  *id = half[1] & 0xffffffffffffull;
  return true;
}
