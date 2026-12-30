#pragma once

#include <stdbool.h>
#include <string.h>

static inline bool aurora_failed_usb_descriptor(const char* instance_id) {
  static const char prefix[] = "USB\\VID_0000&PID_0002\\";
  return _strnicmp(instance_id, prefix, sizeof(prefix) - 1) == 0;
}
