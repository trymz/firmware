// adv_pin_mux -- exclusive ownership of GPIO8/9 on the Cardputer ADV when a 3-in-1
// CC1101 + NRF24L01 + LoRa module puts the nRF24 CE/CSN lines on the keyboard I2C pads.
//
// The state machine below is a transcription of the host-tested prototype in
// arbiter/adv_pin_arbiter.cpp (352 assertions, TSAN/ASan clean). Keep them in sync: the host copy is
// the one that can be exercised without hardware.
//
// Owner model
//   I2C   : Wire1 attached to 8/9. nRF24 CSN/CE are high-Z and held HIGH by the bus pull-ups:
//           CSN high = deselected, CE high but the radio is powered down, so CE does nothing.
//   Radio : Wire1 detached. 8/9 are push-pull GPIOs, CSN HIGH and CE LOW at every hand-over.
//
// Lock order (see PLAN.md): inputLock -> this mutex -> (I2C or SPI transaction).

#include "adv_pin_mux.h"
#include "core/bus_HAL.h"
#include "core/configPins.h"
#include "core/pin_arbiter.h"
#include "globals.h"
#include "modules/NRF24/nrf_common.h"
#include <Wire.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

extern bool UseTCA8418; // interface.cpp: TCA8418 probe succeeded => this is an ADV

#define ADV_MUX_SDA_PIN 8
#define ADV_MUX_SCL_PIN 9

namespace {

enum class Owner : uint8_t { None = 0, I2C, Radio };

SemaphoreHandle_t muxMutex = nullptr;
bool muxReady = false;
Owner owner = Owner::None;
Owner heldUse = Owner::None;
uint16_t depth = 0;
bool radioEverUp = false;
bool i2cRanSinceRadio = false;
bool radioConfigDirty = false;
// Set once a radio role has been taken. From then on the pads go back to the radio as soon as a
// keyboard/codec read is finished, which is what keeps a jammer running while Esc stays readable.
bool radioSessionWanted = false;

// Counters, for the diagnostic build.
uint32_t cHandovers = 0, cI2cSessions = 0, cRadioSessions = 0, cRestores = 0, cTimeouts = 0;

// NEVER print from here. acquire()/release() run on the 10 ms input task, whose stack is 4 KB:
// a single vsnprintf() through Serial.printf() overflows it and trips the stack canary (confirmed
// on hardware: "Debug exception reason: Stack canary watchpoint triggered (InputHandler)", with
// the backtrace landing in trace() -> acquire() -> PinMuxI2CGuard -> InputHandler).
// The counters below are read from the loop task by advPinMuxStats(), which is where printing
// belongs.
inline void trace(const char *) {}

// Give the pads back to I2C. CSN must not stay driven low (it would select the nRF24 for whatever
// SPI traffic runs for the SD card), and CE must not fight the I2C pull-up: both go high-Z and the
// pull-ups hold them HIGH, which is CSN deselected.
void toI2C() {
    if (owner == Owner::I2C) return;
    if (owner == Owner::Radio) {
        nrfPinMuxPark(); // still owns the pads: park the chip over SPI first
        digitalWrite(bruceConfigPins.NRF24_bus.cs, HIGH);
        pinMode(bruceConfigPins.NRF24_bus.cs, INPUT);
        digitalWrite(bruceConfigPins.NRF24_bus.io0, HIGH);
        pinMode(bruceConfigPins.NRF24_bus.io0, INPUT);
        i2cRanSinceRadio = true;
        radioConfigDirty = true;
        cHandovers++;
        trace("radio->i2c: CSN/CE high-Z (CSN deselected), Wire1 attach");
    }
    Wire1.begin(ADV_MUX_SDA_PIN, ADV_MUX_SCL_PIN);
    owner = Owner::I2C;
    cI2cSessions++;
}

// Give the pads to the radio: detach I2C, latch CSN high / CE low, then drive.
void toRadio() {
    if (owner == Owner::I2C) {
        Wire1.end();
        cHandovers++;
        trace("i2c->radio: Wire1 detached");
    }
    digitalWrite(bruceConfigPins.NRF24_bus.cs, HIGH); // latch first so the pad never glitches low
    pinMode(bruceConfigPins.NRF24_bus.cs, OUTPUT);
    digitalWrite(bruceConfigPins.NRF24_bus.io0, LOW);
    pinMode(bruceConfigPins.NRF24_bus.io0, OUTPUT);

    owner = Owner::Radio;
    radioSessionWanted = true;
    cRadioSessions++;

    // I2C clocked CSN with arbitrary MOSI data: the register file is untrusted.
    if (radioEverUp && i2cRanSinceRadio) {
        nrfPinMuxRestore();
        cRestores++;
        trace("radio config re-applied after I2C window");
    }
    radioEverUp = true;
    i2cRanSinceRadio = false;
    radioConfigDirty = false;
}

bool acquire(Owner use, uint32_t timeoutMs) {
    if (!muxReady) return true; // no arbitration needed: behave as a no-op
    // The mutex must be taken before any state is read: depth is only valid for its holder.
    // It is recursive, so a task that already owns it gets it back at once and depth > 0 can only
    // mean "same task, nested".
    TickType_t ticks = (timeoutMs == 0xFFFFFFFFu) ? portMAX_DELAY : pdMS_TO_TICKS(timeoutMs);
    if (xSemaphoreTakeRecursive(muxMutex, ticks) != pdTRUE) {
        cTimeouts++;
        trace("acquire timeout");
        return false;
    }
    if (depth > 0) {
        depth++;
        return true;
    }
    if (owner != use) {
        if (use == Owner::I2C) toI2C();
        else toRadio();
    }
    heldUse = use;
    depth = 1;
    return true;
}

void release() {
    if (!muxReady || depth == 0) return;
    if (--depth > 0) return;
    // An I2C window is over: hand the pads straight back to the radio if it is running. This is
    // what lets a jammer keep working while the keyboard is still read on every key press, and it
    // means the I2C side never has to touch the radio's bus to restore it.
    if (heldUse == Owner::I2C && radioSessionWanted && owner == Owner::I2C) toRadio();
    heldUse = Owner::None;
    xSemaphoreGiveRecursive(muxMutex);
}

} // namespace

bool advPinMuxNeeded() {
    if (!UseTCA8418) return false; // classic Cardputer: sys_i2c is not wired to a radio
    const gpio_num_t sda = bruceConfigPins.sys_i2c.sda;
    const gpio_num_t scl = bruceConfigPins.sys_i2c.scl;
    if (sda < 0 || scl < 0) return false;
    const gpio_num_t cs = bruceConfigPins.NRF24_bus.cs;
    const gpio_num_t ce = bruceConfigPins.NRF24_bus.io0;
    return cs == sda || cs == scl || ce == sda || ce == scl;
}

void advPinMuxInit() {
    if (!advPinMuxNeeded()) return;
    if (muxMutex == nullptr) muxMutex = xSemaphoreCreateRecursiveMutex();
    if (muxMutex == nullptr) {
        Serial.println("[advpin] failed to create mutex - pin muxing disabled");
        return;
    }
    muxReady = true;
    owner = Owner::I2C; // _post_setup_gpio already ran Wire1.begin(8, 9) and probed the TCA8418
    Serial.printf(
        "[advpin] active: NRF24 CS=%d CE=%d share sys_i2c %d/%d\n",
        (int)bruceConfigPins.NRF24_bus.cs,
        (int)bruceConfigPins.NRF24_bus.io0,
        (int)bruceConfigPins.sys_i2c.sda,
        (int)bruceConfigPins.sys_i2c.scl
    );
}

bool advPinMuxIsActive() { return muxReady; }

// A stored configuration in which two peripherals claim the same chip select cannot work for any
// of them. The most common way to get there is the "M5 Cap" preset, which used to be offered in
// the RF menu and applies CC1101 CS=GPIO5 / GDO0=GPIO15 to *both* the CC1101 and the NRF24 while
// GPIO5 is the LoRa CS on this module. Rather than leaving three dead radios, restore the module
// wiring once and persist it.
static bool chipSelectsAreUsable() {
    const int cs[] = {
        (int)bruceConfigPins.CC1101_bus.cs,
        (int)bruceConfigPins.NRF24_bus.cs,
#if !defined(LITE_VERSION)
        (int)bruceConfigPins.LoRa_bus.cs,
#endif
        (int)bruceConfigPins.SDCARD_bus.cs,
    };
    const size_t n = sizeof(cs) / sizeof(cs[0]);
    for (size_t i = 0; i < n; i++) {
        if (cs[i] < 0) return false;
        for (size_t j = i + 1; j < n; j++) {
            if (cs[i] == cs[j]) return false;
        }
    }
    return true;
}

// The ADV defaults put the GPS on GPIO15/13, which are the CC1101 CS and GDO0 on this module.
// A /brucePins.conf written by an older firmware keeps them there, and applyBoardDefault() does
// not override a value that differs from the compiled default.
static bool gpsSitsOnModulePins() {
    return (int)bruceConfigPins.gps_bus.rx == (int)bruceConfigPins.CC1101_bus.cs ||
           (int)bruceConfigPins.gps_bus.tx == (int)bruceConfigPins.CC1101_bus.io0;
}

bool advPinRepairModuleWiring() {
    if (!UseTCA8418) return false; // not an ADV: leave the board's own wiring alone
    const bool csCollide = !chipSelectsAreUsable();
    const bool gpsCollide = gpsSitsOnModulePins();
    if (!csCollide && !gpsCollide) return false;

    bruceConfigPins.CC1101_bus = {(gpio_num_t)40, (gpio_num_t)39, (gpio_num_t)14, (gpio_num_t)15, (gpio_num_t)13,
                                  GPIO_NUM_NC};
    bruceConfigPins.NRF24_bus = {(gpio_num_t)40, (gpio_num_t)39, (gpio_num_t)14, (gpio_num_t)9, (gpio_num_t)8,
                                 GPIO_NUM_NC};
    bruceConfigPins.gps_bus = {(gpio_num_t)1, (gpio_num_t)2};
    bruceConfigPins.saveFile(); // make the repair survive the next boot
    if (csCollide) Serial.println("[advpin] stored chip selects collided -> restored the 3-in-1 wiring");
    if (gpsCollide) Serial.println("[advpin] GPS was on the CC1101 pins -> moved to the Grove port");
    return true;
}

// Safe to call only from a task with a normal stack (loopTask), never from the input task.
void advPinMuxStats() {
    Serial.printf(
        "[advpin] owner=%d depth=%u handovers=%lu i2c=%lu radio=%lu restores=%lu timeouts=%lu\n",
        (int)owner, (unsigned)depth, (unsigned long)cHandovers, (unsigned long)cI2cSessions,
        (unsigned long)cRadioSessions, (unsigned long)cRestores, (unsigned long)cTimeouts
    );
}

// ---- hooks consumed by the generic code (weak no-ops on every other board) ----
bool boardPinMuxAcquireI2C() { return acquire(Owner::I2C, 50); }
void boardPinMuxReleaseI2C() { release(); }
bool boardPinMuxAcquireRadio() { return acquire(Owner::Radio, 500); }
void boardPinMuxReleaseRadio() { release(); }
bool boardPinMuxActive() { return muxReady; }
void boardPinMuxReport() { advPinMuxStats(); }
bool boardPinMuxI2CAllowed() { return !muxReady || owner == Owner::I2C; }
