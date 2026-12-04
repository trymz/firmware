#include "nrf_common.h"
#include "../../core/bus_HAL.h"
#include "../../core/mykeyboard.h"
#include "../../core/pin_arbiter.h"

RF24 NRFradio(bruceConfigPins.NRF24_bus.io0, bruceConfigPins.NRF24_bus.cs);
HardwareSerial NRFSerial = HardwareSerial(2); // Uses UART2 for External NRF's
SPIClass *NRFSPI;

void nrf_info() {
    tft.fillScreen(bruceConfig.bgColor);
    tft.setTextSize(FM);
    tft.setTextColor(TFT_RED, bruceConfig.bgColor);
    tft.drawCentreString("_Disclaimer_", tftWidth / 2, 10, 1);
    tft.setTextColor(TFT_WHITE, bruceConfig.bgColor);
    tft.setTextSize(FP);
    tft.setCursor(15, 33);
    padprintln("These functions were made to be used in a controlled environment for STUDY only.");
    padprintln("");
    padprintln("DO NOT use these functions to harm people or companies, you can go to jail!");
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    padprintln("");
    padprintln(
        "This device is VERY sensible to noise, so long wires or passing near VCC line can make "
        "things go wrong."
    );
    delay(1000);
    while (!check(AnyKeyPress)) { vTaskDelay(pdMS_TO_TICKS(1)); }
}

// The nRF24 was brought up at least once: only then is it safe to talk to it from another task
// (pin park/restore), and only then does its register file need protecting.
static bool nrfRfReady = false;
// Set when the pads were taken away from the radio and given back: whatever profile the caller had
// applied is gone, because the I2C traffic clocked random bytes into the chip.
static bool nrfConfigWasRestored = false;

bool nrfPinMuxReady() { return nrfRfReady; }

bool nrfConsumeConfigRestore() {
    bool restored = nrfConfigWasRestored;
    nrfConfigWasRestored = false;
    return restored;
}

// Brings the chip up on the pins currently in bruceConfigPins, with no locking of its own: every
// caller reaches this either through nrf_start() or from the board's pin arbiter, which already
// owns the pads.
static bool nrfApplyConfig() {
    // Only one SPI slave at a time: deselect the CC1101 and the LoRa first.
    parkSpiSlaves(bruceConfigPins.NRF24_bus.cs);
    pinMode(bruceConfigPins.NRF24_bus.cs, OUTPUT);
    digitalWrite(bruceConfigPins.NRF24_bus.cs, HIGH);
    pinMode(bruceConfigPins.NRF24_bus.io0, OUTPUT);
    digitalWrite(bruceConfigPins.NRF24_bus.io0, LOW);
    delay(5); // Let pins settle before SPI traffic

    NRFSPI =
        acquireSPIBus(bruceConfigPins.NRF24_bus.sck, bruceConfigPins.NRF24_bus.miso, bruceConfigPins.NRF24_bus.mosi);
    if (!NRFSPI) {
        Serial.println("No hardware SPI bus available for NRF24, falling back to default SPI");
        NRFSPI = &SPI;
    }
    delay(10);

    if (!NRFradio.begin(
            NRFSPI,
            rf24_gpio_pin_t(bruceConfigPins.NRF24_bus.io0),
            rf24_gpio_pin_t(bruceConfigPins.NRF24_bus.cs)
        )) {
        nrfRfReady = false;
        return false;
    }
    nrfRfReady = true;
    boardPinMuxReport(); // loop task: safe to print here, unlike the input task
#ifdef ADV_DIAG
    Serial.printf("[nrf] begin ok, isChipConnected=%d CS=%d CE=%d\n",
                  NRFradio.isChipConnected() ? 1 : 0,
                  (int)bruceConfigPins.NRF24_bus.cs,
                  (int)bruceConfigPins.NRF24_bus.io0);
#endif
    return true;
}

void nrfPinMuxPark() {
    // Deliberately empty: the I2C side must never issue SPI transfers.
    //
    // Parking used to call stopListening()/powerDown() here. That runs on whichever task handed
    // the pads back - normally the 10 ms input task - while the radio's owner task (jammer,
    // mousejack, spectrum...) is in the middle of its own SPI transfers on the very same bus.
    // The two sequences interleave inside the SPI driver and take the firmware down: this is what
    // made every NRF24 function reboot the board as soon as a key was processed.
    //
    // Leaving the chip powered is harmless: CE sits on SDA and the I2C pull-ups hold it HIGH, so
    // the radio keeps doing whatever it was doing. The owner re-applies its profile when it gets
    // the pads back (nrfConsumeConfigRestore()).
}

void nrfPinMuxRestore() {
    if (!nrfRfReady) return;
    // Deliberately does NOT touch the SPI bus. This runs on whichever task hands the pads back,
    // which is usually the 10 ms input task with a 4 KB stack: re-running RF24::begin() there
    // meant two blocking delays and the whole RF24 init on that small stack, every time a key
    // interrupt arrived. We only flag that the register file is untrusted; the owner re-applies
    // its own profile when it sees nrfConsumeConfigRestore(), on the task that can afford it.
    nrfConfigWasRestored = true;
}

bool nrf_start(NRF24_MODE mode) {
    bool result = false;
    if (mode == NRF_MODE_DISABLED) return false;

    if (CHECK_NRF_UART(mode)) {
        if (USBserial.getSerialOutput() == &Serial1) {
            displayError("(E) UART already in use", true);
            result = false;
        }
        NRFSerial.begin(115200, SERIAL_8N1, bruceConfigPins.uart_bus.rx, bruceConfigPins.uart_bus.tx);
        Serial.println("NRF24 on Serial Started");
        result = true;
    };

    if (!CHECK_NRF_SPI(mode)) return result;

    // On a board whose NRF24 CE/CSN share the sys_i2c pads (Cardputer ADV 3-in-1), this hands the
    // pads to the radio and restores the chip's configuration if the I2C side used them since.
    PinMuxRadioGuard pins;
    if (!pins.ok()) {
        Serial.println("NRF24: pads busy, not starting");
        return false;
    }
    result = nrfApplyConfig();
    if (result) nrfConfigWasRestored = false; // fresh bring-up: the caller applies its own profile
    return result;
}

NRF24_MODE nrf_setMode() {
    NRF24_MODE mode = NRF_MODE_DISABLED;
    bool nrfSPI = true;
    bool nrfUART = true;
    if (bruceConfigPins.NRF24_bus.checkConflict(GPIO_NUM_NC)) {
        displayError("NRF24 pins not configured", true);
        nrfSPI = false;
    }
    // Serial UART oly display errors on Serial Monitor
    if (bruceConfigPins.NRF24_bus.checkConflict(bruceConfigPins.uart_bus.rx) ||
        bruceConfigPins.NRF24_bus.checkConflict(bruceConfigPins.uart_bus.tx)) {
        Serial.println("NRF24 pins conflict with UART pins");
        nrfUART = false;
    }
    if (bruceConfigPins.uart_bus.checkConflict(GPIO_NUM_NC)) {
        // Not an error: an SPI nRF24 needs no UART pins at all. Logging it on the user
        // console made every SPI NRF24 session look broken.
        log_d("NRF24: no UART pins configured (SPI mode only)");
        nrfUART = false;
    }
    if (nrfSPI && nrfUART) {
        // FIX: having both valid SPI pins AND valid UART pins is not an error.
        // A UART-NRF can't be reliably auto-detected from pin config, so when the
        // SPI pins are configured, default to SPI (the common case — e.g. the
        // M5Stick RF Pack S3 with an SPI nRF24). Previously this branch wrongly
        // raised "NRF24 pins undefined", blocking every SPI-only NRF24 device.
        mode = NRF_MODE_SPI;
    } else if (nrfSPI) {
        mode = NRF_MODE_SPI;
    } else if (nrfUART) {
        mode = NRF_MODE_UART;
    }
    return mode;
}
