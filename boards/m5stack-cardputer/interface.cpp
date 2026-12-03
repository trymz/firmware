#include "adv_pin_mux.h"
#include "core/bus_HAL.h"
#include "modules/rf/rf_utils.h"
#include "core/pin_arbiter.h"
#include "core/powerSave.h"
#include "core/utils.h"
#include "hal/bright/bright.h"
#include <Adafruit_TCA8418.h>
#include <ELECHOUSE_CC1101_SRC_DRV.h>
#include <Keyboard.h>
#include <Wire.h>
#include <interface.h>

#define CAP_CC1101_GDO0_PIN 15
#define TCA8418_I2C_ADDR 0x34
#define TCA8418_SCL_PIN 9
#define TCA8418_SDA_PIN 8

static const HalBrightCurve brightCurve = {
    .pwm_min = 75,
    .pwm_max = 255,
    .gamma = 2.2f,
};

// Cardputer and 1.1 keyboard
Keyboard_Class Keyboard;
// TCA8418 keyboard controller for ADV variant
Adafruit_TCA8418 tca;
bool UseTCA8418 = false; // Set to true to use TCA8418 (Cardputer ADV)

// Keyboard state variables
bool fn_key_pressed = false;
bool shift_key_pressed = false;
bool caps_lock = false;

constexpr unsigned long TCA8418_REPEAT_START_MS = 350;
constexpr unsigned long TCA8418_REPEAT_MS = 150;

int handleSpecialKeys(uint8_t row, uint8_t col, bool pressed);
void mapRawKeyToPhysical(uint8_t rawValue, uint8_t &row, uint8_t &col);

char getKeyChar(uint8_t row, uint8_t col) {
    char keyVal;
    if (shift_key_pressed ^ caps_lock) {
        keyVal = _key_value_map[row][col].value_second;
    } else {
        keyVal = _key_value_map[row][col].value_first;
    }
    return keyVal;
}

int handleSpecialKeys(uint8_t row, uint8_t col, bool pressed) {
    char keyVal = _key_value_map[row][col].value_first;
    switch (keyVal) {
        case 0xFF:
            fn_key_pressed = pressed;
            if (fn_key_pressed) Serial.println("FN Pressed");
            else Serial.println("FN Released");
            return 1;
        case 0x81:
            shift_key_pressed = pressed;
            if (shift_key_pressed) Serial.println("Shift Pressed");
            else Serial.println("Shift Released");
            if (shift_key_pressed && fn_key_pressed) {
                caps_lock = !caps_lock;
                if (caps_lock) Serial.println("CAPS Lock activated");
                else Serial.println("CAPS Lock DEactivated");
                shift_key_pressed = false;
                fn_key_pressed = false;
            }
            return 1;
        default: break;
    }
    return 0;
}

/***************************************************************************************
** Function name: mapRawKeyToPhysical()
** Location: interface.cpp
** Description:   initial mapping for keyboard
***************************************************************************************/
inline void mapRawKeyToPhysical(uint8_t keyvalue, uint8_t &row, uint8_t &col) {
    const uint8_t u = keyvalue % 10; // 1..8
    const uint8_t t = keyvalue / 10; // 0..6

    if (u >= 1 && u <= 8 && t <= 6) {
        const uint8_t u0 = u - 1;   // 0..7
        row = u0 & 0x03;            // bits [1:0] => 0..3
        col = (t << 1) | (u0 >> 2); // t*2 + bit2(u0) => 0..13
    } else {
        row = 0xFF; // invalid
        col = 0xFF;
    }
}

/***************************************************************************************
** Function name: _setup_gpio()
** Location: main.cpp
** Description:   initial setup for the device
***************************************************************************************/
void _setup_gpio() {
    // MCLK stays NC: the ES8311 on the ADV derives it from BCLK, and GPIO43 is LRCLK only --
    // routing MCLK to the same GPIO would overwrite LRCLK in the GPIO matrix.
    bruceConfigPins.speaker_bus = {(gpio_num_t)41, (gpio_num_t)43, (gpio_num_t)42, GPIO_NUM_NC};
    // Cardputer classic wiring: PDM mic. The ADV switches to I2S in _post_setup_gpio().
    bruceConfigPins.mic_bus = {(gpio_num_t)43, (gpio_num_t)46, GPIO_NUM_NC, MIC_TYPE_PDM};
    bruceConfigPins.i2c_bus = {(gpio_num_t)2, (gpio_num_t)1};   // sda, scl (Grove)
    bruceConfigPins.sys_i2c = {(gpio_num_t)-1, (gpio_num_t)-1}; // -1 unless ADV variant detected
    bruceConfigPins.rfTx = 2;
    bruceConfigPins.rfRx = 1;
    bruceConfigPins.irTx = 44;
    bruceConfigPins.irRx = 1;
    bruceConfigPins.rotation = 1;
    bruceConfigPins.badusb_bus = {(gpio_num_t)1, (gpio_num_t)2}; // rx, tx (CH9329)
    // Board's default/generic SPI bus, shared with SDCARD (used by drivers without their own bus,
    // e.g. the RC522-SPI RFID2 driver)
    bruceConfigPins.outer_bus = {(gpio_num_t)40, (gpio_num_t)39, (gpio_num_t)14, (gpio_num_t)1};
    // Connections use a microSD sniffer module sharing SPI with SDCARD (CS=GROVE_SCL)
    bruceConfigPins.CC1101_bus = {
        (gpio_num_t)40, (gpio_num_t)39, (gpio_num_t)14, (gpio_num_t)1, (gpio_num_t)2, GPIO_NUM_NC
    }; // sck,miso,mosi,cs,gdo0,gdo2
    bruceConfigPins.NRF24_bus = {
        (gpio_num_t)40, (gpio_num_t)39, (gpio_num_t)14, (gpio_num_t)1, (gpio_num_t)2
    }; // sck,miso,mosi,cs(ss),ce
#if !defined(LITE_VERSION)
    bruceConfigPins.W5500_bus = {
        (gpio_num_t)40, (gpio_num_t)39, (gpio_num_t)14, (gpio_num_t)1, (gpio_num_t)2, GPIO_NUM_NC
    }; // sck,miso,mosi,cs,int,rst
    bruceConfigPins.LoRa_bus = {
        (gpio_num_t)40, (gpio_num_t)39, (gpio_num_t)14, (gpio_num_t)5, (gpio_num_t)3, (gpio_num_t)4
    }; // sck,miso,mosi,cs,rst,dio0
#endif
    bruceConfigPins.SDCARD_bus = {
        (gpio_num_t)40, (gpio_num_t)39, (gpio_num_t)14, (gpio_num_t)12
    }; // sck,miso,mosi,cs
    // RFID2 (RC522-SPI driver) shares the default SPI port; same cs as CC1101/NRF24
    bruceConfigPins.PN532_bus = {(gpio_num_t)40, (gpio_num_t)39, (gpio_num_t)14, (gpio_num_t)1};
    // No alt wiring preset is offered on this board. The "M5 Cap" preset drives CC1101 CS on
    // GPIO5 and GDO0 on GPIO15 -- on a 3-in-1 module those are the LoRa chip select and the CC1101
    // chip select, and setRFModuleMenu() also applies the preset to NRF24_bus, so picking it
    // silently breaks all three radios and persists it to /brucePins.conf. Users of this build
    // configure the module through Config > Pins, which edits one bus at a time.

    //    Keyboard.begin();
    pinMode(0, INPUT);
    pinMode(5, OUTPUT);
    // Set GPIO5 HIGH for SD card compatibility (thx for the tip @bmorcelli & 7h30th3r0n3)
    digitalWrite(5, HIGH);
}
volatile bool kb_interrupt = false;
void IRAM_ATTR gpio_isr_handler(void *arg) {
    kb_interrupt = true;
    // static long i = 0;
    // Serial.printf("interrupt %ld\n", i++);
}
void _post_setup_gpio() {
    hal_bright_attach(TFT_BL);
    hal_bright_set(TFT_BL, 100, brightCurve);
    // Initialize TCA8418 I2C keyboard controller
    Serial.println("DEBUG: Cardputer ADV - Initializing TCA8418 keyboard");

    // Use correct I2C pins for Cardputer ADV
    Serial.printf("DEBUG: Initializing I2C with SDA=%d, SCL=%d\n", TCA8418_SDA_PIN, TCA8418_SCL_PIN);
    Wire1.begin(TCA8418_SDA_PIN, TCA8418_SCL_PIN);
    delay(100);

    // Scan I2C bus to see what's available
    Serial.println("DEBUG: Scanning I2C bus...");
    byte found_devices = 0;
    for (byte i = 1; i < 127; i++) {
        Wire1.beginTransmission(i);
        if (Wire1.endTransmission() == 0) {
            Serial.printf("DEBUG: Found I2C device at address 0x%02X\n", i);
            found_devices++;
        }
    }
    Serial.printf("DEBUG: Found %d I2C devices\n", found_devices);

    // Try to initialize TCA8418
    Serial.printf("DEBUG: Attempting to initialize TCA8418 at address 0x%02X\n", TCA8418_I2C_ADDR);
    UseTCA8418 = tca.begin(TCA8418_I2C_ADDR, &Wire1);

    if (!UseTCA8418) {
        Serial.println("ADV  : Failed to initialize TCA8418!");
        Serial.println("Probable standard Cardputer detected, switching to Keyboard library");
        Wire1.end();
        Keyboard.begin();
        return;
    }
    // Cardputer ADV wiring defaults, applied after the TCA8418 probe detects the ADV
    // hardware. This hook runs after /brucePins.conf was loaded, so every pin goes through
    // applyBoardDefault(): a value that already differs from the _setup_gpio() default came
    // from the conf file and the user's wiring wins (issue #2937).
    applyBoardDefault(bruceConfigPins.sys_i2c.sda, brucePinsSetupDefaults.sys_i2c.sda, (gpio_num_t)8);
    applyBoardDefault(bruceConfigPins.sys_i2c.scl, brucePinsSetupDefaults.sys_i2c.scl, (gpio_num_t)9);

    // Cardputer ADV reads the mic through the ES8311 codec over MSB/left-justified I2S instead
    // of the classic Cardputer's PDM wiring; GPIO43 is the shared LRCLK.
    applyBoardDefault(bruceConfigPins.mic_bus.clk, brucePinsSetupDefaults.mic_bus.clk, (gpio_num_t)41);
    applyBoardDefault(bruceConfigPins.mic_bus.ws, brucePinsSetupDefaults.mic_bus.ws, (gpio_num_t)43);
    applyBoardDefault(bruceConfigPins.mic_bus.data, brucePinsSetupDefaults.mic_bus.data, (gpio_num_t)46);
    applyBoardDefault(
        bruceConfigPins.mic_bus.type, brucePinsSetupDefaults.mic_bus.type, (int)MIC_TYPE_I2S_MSB
    );

    // GPIO15/13 are the 3-in-1 module's CC1101 CS and GDO0, so the ADV GPS default moves to the
    // Grove port (RX=1, TX=2) instead. A GPS on Grove and an I2C module on Grove can't be used at
    // the same time - that limitation is inherent to having a single Grove connector.
    applyBoardDefault(bruceConfigPins.gps_bus.rx, brucePinsSetupDefaults.gps_bus.rx, (gpio_num_t)1);
    applyBoardDefault(bruceConfigPins.gps_bus.tx, brucePinsSetupDefaults.gps_bus.tx, (gpio_num_t)2);
    applyBoardDefault(bruceConfigPins.gpsBaudrate, brucePinsSetupDefaults.gpsBaudrate, 115200);

    applyBoardDefault(bruceConfigPins.CC1101_bus.sck, brucePinsSetupDefaults.CC1101_bus.sck, (gpio_num_t)40);
    applyBoardDefault(
        bruceConfigPins.CC1101_bus.miso, brucePinsSetupDefaults.CC1101_bus.miso, (gpio_num_t)39
    );
    applyBoardDefault(
        bruceConfigPins.CC1101_bus.mosi, brucePinsSetupDefaults.CC1101_bus.mosi, (gpio_num_t)14
    );
    // 3-in-1 module wiring: CC1101 CS on 15, GDO0 on 13.
    applyBoardDefault(bruceConfigPins.CC1101_bus.cs, brucePinsSetupDefaults.CC1101_bus.cs, (gpio_num_t)15);
    applyBoardDefault(bruceConfigPins.CC1101_bus.io0, brucePinsSetupDefaults.CC1101_bus.io0, (gpio_num_t)13);

    applyBoardDefault(bruceConfigPins.NRF24_bus.sck, brucePinsSetupDefaults.NRF24_bus.sck, (gpio_num_t)40);
    applyBoardDefault(bruceConfigPins.NRF24_bus.miso, brucePinsSetupDefaults.NRF24_bus.miso, (gpio_num_t)39);
    applyBoardDefault(bruceConfigPins.NRF24_bus.mosi, brucePinsSetupDefaults.NRF24_bus.mosi, (gpio_num_t)14);
    // 3-in-1 module wiring: nRF24 CSN on 9, CE on 8. Both are also the TCA8418 I2C pads, so the
    // board-mux arbiter below has to arbitrate them (see adv_pin_mux.cpp / PLAN.md).
    applyBoardDefault(bruceConfigPins.NRF24_bus.cs, brucePinsSetupDefaults.NRF24_bus.cs, (gpio_num_t)9);
    applyBoardDefault(bruceConfigPins.NRF24_bus.io0, brucePinsSetupDefaults.NRF24_bus.io0, (gpio_num_t)8);

    // Repair a stored configuration that cannot work (two peripherals on one chip select) before
    // anything reads these pins, then arm the arbiter BEFORE parking the CS: parkSpiSlaves() must
    // know that GPIO9 is currently SCL, or it would drive it as GPIO and kill the I2C bus.
    advPinRepairModuleWiring();
    advPinMuxInit();

    // One unconditional line with the wiring actually in use: the first thing to look at when a
    // radio reports "not found".
    Serial.printf(
        "[m5adv] pins: cc1101 cs=%d gdo0=%d | nrf24 cs=%d ce=%d | lora cs=%d rst=%d dio0=%d | "
        "sd cs=%d | sys_i2c %d/%d | gps %d/%d | mux=%d\n",
        (int)bruceConfigPins.CC1101_bus.cs,
        (int)bruceConfigPins.CC1101_bus.io0,
        (int)bruceConfigPins.NRF24_bus.cs,
        (int)bruceConfigPins.NRF24_bus.io0,
        (int)bruceConfigPins.LoRa_bus.cs,
        (int)bruceConfigPins.LoRa_bus.io0,
        (int)bruceConfigPins.LoRa_bus.io2,
        (int)bruceConfigPins.SDCARD_bus.cs,
        (int)bruceConfigPins.sys_i2c.sda,
        (int)bruceConfigPins.sys_i2c.scl,
        (int)bruceConfigPins.gps_bus.rx,
        (int)bruceConfigPins.gps_bus.tx,
        advPinMuxIsActive() ? 1 : 0
    );

    // Every SPI slave must start deselected: they all share SCK/MISO/MOSI with the SD card.
    // Pads currently lent to Wire1 are skipped by parkSpiSlaves() itself.
    parkSpiSlaves(); // CC1101 + NRF24 + LoRa, from bruceConfigPins
    if (bruceConfigPins.SDCARD_bus.cs != GPIO_NUM_NC && bruceConfigPins.SDCARD_bus.cs >= 0) {
        pinMode(bruceConfigPins.SDCARD_bus.cs, OUTPUT);
        digitalWrite(bruceConfigPins.SDCARD_bus.cs, HIGH);
    }

    // Unconditional one-line proof that the I2C pads survived the chip-select parking: a CS that
    // is also SCL/SDA (the nRF24 CSN is SCL here) would take the pad away from Wire1 and this
    // transaction would fail. Rule it out before anything else when the keyboard misbehaves.
    Wire1.beginTransmission(TCA8418_I2C_ADDR);
    Serial.printf(
        "[advpin] I2C self-check after CS parking: %s\n", Wire1.endTransmission() == 0 ? "ok" : "FAILED"
    );

    // Probe the CC1101 on the module wiring and make it the RF module by default when it answers.
    // Without this the RF menu can end up on "M5 RF433T/R", whose Spectrum path reads GPIO1 (the
    // single-pin receiver) and therefore captures nothing, and whose RSSI path refuses with
    // "only for CC1101 module".
    {
        parkSpiSlaves(bruceConfigPins.CC1101_bus.cs);
        initCC1101once(acquireSPIBus(
            bruceConfigPins.CC1101_bus.sck,
            bruceConfigPins.CC1101_bus.miso,
            bruceConfigPins.CC1101_bus.mosi
        ));
        ELECHOUSE_cc1101.Init();
        // Do not use getCC1101(): it only checks VERSION > 0, so a floating MISO (0xFF) reports a
        // chip that isn't there. Read the version register and reject the two "no chip" values.
        const uint8_t cc1101Version = (uint8_t)ELECHOUSE_cc1101.SpiReadStatus(CC1101_VERSION);
        const bool cc1101Found = (cc1101Version != 0x00 && cc1101Version != 0xFF);
        if (cc1101Found) ELECHOUSE_cc1101.setSidle();
        parkSpiSlaves(); // leave every radio CS deselected after the probe
        Serial.printf(
            "[m5adv] cc1101 probe: %s (version=0x%02X rfModule=%d)\n",
            cc1101Found ? "FOUND" : "NOT FOUND",
            cc1101Version,
            (int)bruceConfigPins.rfModule
        );
        if (cc1101Found && bruceConfigPins.rfModule != CC1101_SPI_MODULE) {
            bruceConfigPins.setRfModule(CC1101_SPI_MODULE); // persists it
            Serial.println("[m5adv] rfModule set to CC1101");
        }
    }

    tca.matrix(7, 8);
    tca.flush();
    // Pull-up: an open-drain INT from the TCA8418 must never be left floating, or it reads LOW
    // forever and every input pass looks like a key event.
    pinMode(11, INPUT_PULLUP);
    attachInterruptArg(digitalPinToInterrupt(11), gpio_isr_handler, nullptr, CHANGE);
    tca.enableInterrupts();

#ifdef ADV_DIAG
    Serial.println("[advdiag] pins after _post_setup_gpio:");
    Serial.printf(
        "[advdiag]  sd=%d sck=%d miso=%d mosi=%d\n",
        (int)bruceConfigPins.SDCARD_bus.cs,
        (int)bruceConfigPins.SDCARD_bus.sck,
        (int)bruceConfigPins.SDCARD_bus.miso,
        (int)bruceConfigPins.SDCARD_bus.mosi
    );
    Serial.printf(
        "[advdiag]  cc1101 cs=%d gdo0=%d\n",
        (int)bruceConfigPins.CC1101_bus.cs,
        (int)bruceConfigPins.CC1101_bus.io0
    );
    Serial.printf(
        "[advdiag]  nrf24  cs=%d ce=%d\n",
        (int)bruceConfigPins.NRF24_bus.cs,
        (int)bruceConfigPins.NRF24_bus.io0
    );
    Serial.printf(
        "[advdiag]  lora   cs=%d rst=%d dio0=%d\n",
        (int)bruceConfigPins.LoRa_bus.cs,
        (int)bruceConfigPins.LoRa_bus.io0,
        (int)bruceConfigPins.LoRa_bus.io2
    );
    Serial.printf(
        "[advdiag]  sys_i2c sda=%d scl=%d  gps rx=%d tx=%d  mux=%d\n",
        (int)bruceConfigPins.sys_i2c.sda,
        (int)bruceConfigPins.sys_i2c.scl,
        (int)bruceConfigPins.gps_bus.rx,
        (int)bruceConfigPins.gps_bus.tx,
        advPinMuxIsActive() ? 1 : 0
    );
#endif
}

/*********************************************************************
** Function: setBrightness
** location: settings.cpp
** set brightness value
**********************************************************************/
void _setBrightness(uint8_t brightval) { hal_bright_set(TFT_BL, brightval, brightCurve); }

/*********************************************************************
** Function: InputHandler
** Handles the variables PrevPress, NextPress, SelPress, AnyKeyPress and EscPress
**********************************************************************/
void InputHandler(void) {
    static unsigned long tm = 0;
    static unsigned long nextRepeatTime = 0;
    static unsigned long prevRepeatTime = 0;
    static unsigned long upRepeatTime = 0;
    static unsigned long downRepeatTime = 0;

    static bool sel = false;
    static bool prev = false;
    static bool next = false;
    static bool up = false;
    static bool down = false;
    static bool esc = false;
    static bool del = false;
    static bool gui = false;
    static bool alt = false;
    static bool ctrl = false;

    bool arrow_up = false;
    bool arrow_dw = false;
    bool arrow_ry = false;
    bool arrow_le = false;
    if (!UseTCA8418 && millis() - tm < 200 && !LongPress) return;

    if (digitalRead(0) == LOW) { // GPIO0 button, shoulder button
        tm = millis();
        if (!wakeUpScreen()) yield();
        else return;
        SelPress = true;
        AnyKeyPress = true;
    }

    if (UseTCA8418) {
        bool keyEventHandled = false;
        bool nextPulse = false;
        bool prevPulse = false;
        bool upPulse = false;
        bool downPulse = false;
        bool delPulse = false;
        bool keyPulse = false;
        keyStroke key;

        if (kb_interrupt || digitalRead(11) == LOW) {
            // GPIO8/9 carry both this I2C bus and the nRF24 CE/CSN on the 3-in-1 wiring: keep them
            // on I2C for the whole drain, and let the board park the radio meanwhile.
            PinMuxI2CGuard _pinMuxGuard;
            if (!_pinMuxGuard.ok()) return; // bus not ours (rare timeout): retry next pass
            if (!kb_interrupt && digitalRead(11) == LOW) {
                detachInterrupt(digitalPinToInterrupt(11));
                attachInterruptArg(digitalPinToInterrupt(11), gpio_isr_handler, nullptr, CHANGE);
                // No logging here: this runs on the 4 KB input task, where a vsnprintf through
                // Serial overflows the stack and trips the canary.
                kb_interrupt = true;
            }

            while (tca.available() > 0) {
                int keyEvent = tca.getEvent();
                bool pressed = (keyEvent & 0x80); // Bit 7: 1 Pressed, 0 Released
                uint8_t value = keyEvent & 0x7F;  // Bits 0-6: key value

                uint8_t row, col;
                mapRawKeyToPhysical(value, row, col);
                if (row >= 4 || col >= 14) continue;
                if (wakeUpScreen()) continue;

                AnyKeyPress = true;
                keyEventHandled = true;

                if (handleSpecialKeys(row, col, pressed) > 0) continue;

                if (!pressed) { KeyStroke.Clear(); }

                char keyVal = getKeyChar(row, col);

                if (keyVal == KEY_BACKSPACE && col == 13) {
                    del = pressed;
                    esc = pressed;
                    if (pressed) delPulse = true;
                } else if (keyVal == '`') {
                    esc = pressed;
                } else if (keyVal == KEY_ENTER && col == 13) {
                    sel = pressed;
                } else if (keyVal == ';') {
                    up = pressed;
                    arrow_up = pressed;
                    if (pressed) {
                        prev = true;
                        prevPulse = true;
                        upPulse = true;
                        prevRepeatTime = millis() + TCA8418_REPEAT_START_MS;
                        upRepeatTime = millis() + TCA8418_REPEAT_START_MS;
                    } else {
                        prev = false;
                    }
                } else if (keyVal == ',') {
                    prev = pressed;
                    arrow_le = pressed;
                    if (pressed) {
                        prevPulse = true;
                        prevRepeatTime = millis() + TCA8418_REPEAT_START_MS;
                    }
                } else if (keyVal == '.') {
                    down = pressed;
                    arrow_dw = pressed;
                    if (pressed) {
                        next = true;
                        nextPulse = true;
                        downPulse = true;
                        nextRepeatTime = millis() + TCA8418_REPEAT_START_MS;
                        downRepeatTime = millis() + TCA8418_REPEAT_START_MS;
                    } else {
                        next = false;
                    }
                } else if (keyVal == '/') {
                    next = pressed;
                    arrow_ry = pressed;
                    if (pressed) {
                        nextPulse = true;
                        nextRepeatTime = millis() + TCA8418_REPEAT_START_MS;
                    }
                } else if (keyVal == 0xFF) {
                    key.fn = pressed;
                } else if (keyVal == KEY_LEFT_CTRL) {
                    ctrl = pressed;
                } else if (keyVal == KEY_LEFT_ALT) {
                    alt = pressed;
                } else if (keyVal == KEY_OPT) {
                    gui = pressed;
                }

                if (!pressed) continue;

                if (gui) {
                    key.gui = true;
                    key.modifier_keys.emplace_back(KEY_OPT);
                    key.hid_keys.emplace_back(KEY_OPT);
                    keyPulse = true;
                }
                if (alt) {
                    key.alt = true;
                    key.modifier_keys.emplace_back(KEY_LEFT_ALT);
                    key.hid_keys.emplace_back(KEY_LEFT_ALT);
                    keyPulse = true;
                }
                if (ctrl) {
                    key.ctrl = true;
                    key.modifier_keys.emplace_back(KEY_LEFT_CTRL);
                    key.hid_keys.emplace_back(KEY_LEFT_CTRL);
                    keyPulse = true;
                }
                if (shift_key_pressed) {
                    key.modifier_keys.emplace_back(KEY_LEFT_SHIFT);
                    key.hid_keys.emplace_back(KEY_LEFT_SHIFT);
                    keyPulse = true;
                }
                if (sel) {
                    key.enter = true;
                    key.exit_key = true;
                    keyPulse = true;
                }
                if (fn_key_pressed) {
                    key.fn = true;
                    keyPulse = true;
                }

                if (keyVal != 0xFF && !sel && !gui && !alt && !ctrl && !del && keyVal != KEY_LEFT_SHIFT) {
                    if (fn_key_pressed && arrow_up) key.word.emplace_back(0xDA);
                    else if (fn_key_pressed && arrow_dw) key.word.emplace_back(0xD9);
                    else if (fn_key_pressed && arrow_ry) key.word.emplace_back(0xD7);
                    else if (fn_key_pressed && arrow_le) key.word.emplace_back(0xD8);
                    else if (fn_key_pressed && keyVal == '`') key.word.emplace_back(0xB1);
                    else key.word.emplace_back(keyVal);
                    keyPulse = true;
                }
            }

            tca.writeRegister(TCA8418_REG_INT_STAT, 1);
            int intstat = tca.readRegister(TCA8418_REG_INT_STAT);
            if ((intstat & 0x01) == 0) { kb_interrupt = false; }
        }

        unsigned long now = millis();
        if (next && now >= nextRepeatTime) {
            nextPulse = true;
            nextRepeatTime = now + TCA8418_REPEAT_MS;
        }
        if (prev && now >= prevRepeatTime) {
            prevPulse = true;
            prevRepeatTime = now + TCA8418_REPEAT_MS;
        }
        if (up && now >= upRepeatTime) {
            upPulse = true;
            upRepeatTime = now + TCA8418_REPEAT_MS;
        }
        if (down && now >= downRepeatTime) {
            downPulse = true;
            downRepeatTime = now + TCA8418_REPEAT_MS;
        }

        if (!keyEventHandled && !nextPulse && !prevPulse && !upPulse && !downPulse && !LongPress) {
            sel = false;
            esc = false;
        }

        if (delPulse) {
            key.del = true;
            key.pressed = true;
            if (fn_key_pressed) {
                key.word.emplace_back(0xD4);
                key.del = false;
                key.fn = false;
                del = false;
                fn_key_pressed = false;
            }
            keyPulse = true;
        }

        if (keyPulse) {
            key.pressed = true;
            KeyStroke = key;
        } else if (!nextPulse && !prevPulse && !upPulse && !downPulse) {
            KeyStroke.Clear();
        }

        if (nextPulse || prevPulse || upPulse || downPulse || keyPulse) AnyKeyPress = true;

        NextPress = nextPulse;
        PrevPress = prevPulse;
        UpPress = upPulse;
        DownPress = downPulse;
        if (!SelPress) SelPress = sel;
        EscPress = esc;
        tm = now;
    } else {
        Keyboard.update();
        if (Keyboard.isPressed()) {
            tm = millis();
            if (!wakeUpScreen()) AnyKeyPress = true;
            else return;
            keyStroke key;
            Keyboard_Class::KeysState status = Keyboard.keysState();
            for (auto i : status.hid_keys) key.hid_keys.emplace_back(i);
            for (auto i : status.word) {
                if (i == '`' || i == KEY_BACKSPACE) EscPress = true;

                if (i == ';') {
                    arrow_up = true;
                    PrevPress = true;
                }
                if (i == '.') {
                    arrow_dw = true;
                    NextPress = true;
                }
                if (i == '/') {
                    arrow_ry = true;
                    NextPress = true;
                    NextPagePress = true;
                }
                if (i == ',') {
                    arrow_le = true;
                    PrevPress = true;
                    PrevPagePress = true;
                }
                if (status.fn && arrow_up) key.word.emplace_back(0xDA);
                else if (status.fn && arrow_dw) key.word.emplace_back(0xD9);
                else if (status.fn && arrow_ry) key.word.emplace_back(0xD7);
                else if (status.fn && arrow_le) key.word.emplace_back(0xD8);
                else if (status.fn && i == '`') key.word.emplace_back(0xB1);
                else key.word.emplace_back(i);
            }
            // Add CTRL, ALT and Tab to keytroke without modifier
            key.alt = status.alt;
            key.ctrl = status.ctrl;
            key.gui = status.opt;
            // Add Tab key
            if (status.tab) key.word.emplace_back(0xB3);

            for (auto i : status.modifier_keys) key.modifier_keys.emplace_back(i);
            if (status.del) key.del = true;
            if (status.enter) {
                key.enter = true;
                key.exit_key = true;
                SelPress = true;
            }
            if (status.fn) key.fn = true;
            if (key.fn && key.del) {
                key.word.emplace_back(0xD4);
                key.del = false;
                key.fn = false;
            }
            key.pressed = true;
            KeyStroke = key;
        } else KeyStroke.Clear();
    }
}

/*********************************************************************
** Function: powerOff
** location: mykeyboard.cpp
** Turns off the device (or try to)
**********************************************************************/
void powerOff() {}

/*********************************************************************
** Function: checkReboot
** location: mykeyboard.cpp
** Btn logic to turn off the device (name is odd btw)
**********************************************************************/
void checkReboot() {}

/*********************************************************************
** Function: _setup_codec_speaker
** location: modules/others/audio.cpp
** Handles audio CODEC to enable/disable speaker
**********************************************************************/
void _setup_codec_speaker(bool enable) {
    if (!UseTCA8418) return;

    static constexpr const uint8_t enabled_bulk_data[] = {
        2, 0x00, 0x80, // 0x00 RESET/  CSM POWER ON
        2, 0x01, 0xB5, // 0x01 CLOCK_MANAGER/ MCLK=BCLK
        2, 0x02, 0x18, // 0x02 CLOCK_MANAGER/ MULT_PRE=3
        2, 0x0D, 0x01, // 0x0D SYSTEM/ Power up analog circuitry
        2, 0x12, 0x00, // 0x12 SYSTEM/ power-up DAC - NOT default
        2, 0x13, 0x10, // 0x13 SYSTEM/ Enable output to HP drive - NOT default
        2, 0x32, 0xBF, // 0x32 DAC/ DAC volume (0xBF == ±0 dB )
        2, 0x37, 0x08, // 0x37 DAC/ Bypass DAC equalizer - NOT default
        0
    };
    static constexpr const uint8_t disabled_bulk_data[] = {0};

    {
        PinMuxI2CGuard _pinMuxGuard;
        if (_pinMuxGuard.ok()) i2c_bulk_write(&Wire1, ES8311_ADDR, enable ? enabled_bulk_data : disabled_bulk_data);
    }
}

/*********************************************************************
** Function: _setup_codec_mic
** location: modules/others/mic.cpp
** Handles audio CODEC to enable/disable microphone
**********************************************************************/
void _setup_codec_mic(bool enable) {
    if (!UseTCA8418) return;

    static constexpr const uint8_t enabled_bulk_data[] = {
        2, 0x00, 0x80, // 0x00 RESET/  CSM POWER ON
        2, 0x01, 0xBA, // 0x01 CLOCK_MANAGER/ MCLK=BCLK
        2, 0x02, 0x18, // 0x02 CLOCK_MANAGER/ MULT_PRE=3
        2, 0x0D, 0x01, // 0x0D SYSTEM/ Power up analog circuitry
        2, 0x0E, 0x02, // 0x0E SYSTEM/ : Enable analog PGA, enable ADC modulator
        2, 0x14, 0x10, // ES8311_ADC_REG14 : select Mic1p-Mic1n / PGA GAIN (minimum)
        2, 0x17, 0xBF, // ES8311_ADC_REG17 : ADC_VOLUME 0xBF == ± 0 dB
        2, 0x1C, 0x6A, // ES8311_ADC_REG1C : ADC Equalizer bypass, cancel DC offset in digital domain
        0
    };
    static constexpr const uint8_t disabled_bulk_data[] = {
        2,
        0x0D,
        0xFC, // 0x0D SYSTEM/ Power down analog circuitry
        2,
        0x0E,
        0x6A, // 0x0E SYSTEM
        2,
        0x00,
        0x00, // 0x00 RESET/  CSM POWER DOWN
        0
    };

    {
        PinMuxI2CGuard _pinMuxGuard;
        if (_pinMuxGuard.ok()) i2c_bulk_write(&Wire1, ES8311_ADDR, enable ? enabled_bulk_data : disabled_bulk_data);
    }
}
