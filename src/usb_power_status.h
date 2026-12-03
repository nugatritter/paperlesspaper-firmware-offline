#pragma once
#include <stdbool.h>

#define USBC_ADDR 0x21
#define FUSB_STATUS 0x11

static inline bool validVbus(int status) {
   return status >= 0 && (status & 0x48) == 0x08; // VBUSOK set, VSAFE0V clear.
}
