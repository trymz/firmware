#ifndef __NRF_COMMON_H
#define __NRF_COMMON_H
#include <RF24.h>
#include <globals.h>

enum NRF24_MODE {
    NRF_MODE_DISABLED, // 0b00
    NRF_MODE_SPI,      // 0b01
    NRF_MODE_UART,     // 0b10
    NRF_MODE_BOTH      // 0b11
};
#define CHECK_NRF_SPI(mode) (mode & NRF_MODE_SPI)
#define CHECK_NRF_UART(mode) (mode & NRF_MODE_UART)
#define CHECK_NRF_BOTH(mode) (mode == NRF_MODE_BOTH)

extern RF24 NRFradio;
extern HardwareSerial NRFSerial; // Uses UART2 for External NRF's

NRF24_MODE nrf_setMode();

bool nrf_start(NRF24_MODE mode);

// Pin multiplexing support (Cardputer ADV: nRF24 CE/CSN sit on the keyboard I2C pads).
// nrf_start() only brings the chip up; these let the board arbitrate the pads around it.
void nrfPinMuxPark();     // stop the radio and power it down; the pads may then leave the radio
void nrfPinMuxRestore();  // the radio got its pads back: re-apply the full configuration
bool nrfConsumeConfigRestore(); // true once after a restore, so the caller can re-apply its profile
bool nrfPinMuxReady();    // the chip was brought up at least once

void nrf_info();
#endif
