#pragma once

// Cardputer ADV pin multiplexing for a 3-in-1 CC1101 + NRF24L01 + LoRa module, whose nRF24 CE/CSN
// lines share GPIO8/9 with the TCA8418 keyboard I2C bus. See adv_pin_mux.cpp.

// True when the configured NRF24 pins actually overlap sys_i2c. On a classic Cardputer (no TCA8418)
// this is false and nothing below has any effect.
bool advPinMuxNeeded();

// Creates the recursive mutex and marks the pads as owned by I2C. Call once, at the end of
// _post_setup_gpio(), after Wire1.begin(8, 9) and the TCA8418 probe succeeded.
void advPinMuxInit();

bool advPinMuxIsActive();

// Restores the 3-in-1 module wiring when the stored one is self-contradictory (two peripherals on
// the same chip select) and persists it. Returns true when a repair happened. Call before
// advPinMuxInit().
bool advPinRepairModuleWiring();

// Diagnostic build only: dumps owner/depth/counters on the serial console.
void advPinMuxStats();
