#include "pin_arbiter.h"

// Default implementations for every board that doesn't multiplex the sys_i2c pads with a radio.
// A board overrides the ones it needs; the linker picks the strong board definition.

bool __attribute__((weak)) boardPinMuxAcquireI2C() { return true; }
void __attribute__((weak)) boardPinMuxReleaseI2C() {}
bool __attribute__((weak)) boardPinMuxAcquireRadio() { return true; }
void __attribute__((weak)) boardPinMuxReleaseRadio() {}
bool __attribute__((weak)) boardPinMuxActive() { return false; }
void __attribute__((weak)) boardPinMuxReport() {}
bool __attribute__((weak)) boardPinMuxI2CAllowed() { return true; }
