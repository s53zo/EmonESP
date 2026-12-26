#pragma once
#include <stddef.h>
#include <string.h>

// PubSubClient supplies a byte span that need not have a terminating NUL.
template<size_t N>
bool copyCommand(char (&out)[N], const unsigned char *data, size_t size) {
  if (size >= N || (size && (!data || memchr(data, 0, size)))) return false;
  if (size) memcpy(out, data, size);
  out[size] = 0;
  return true;
}
