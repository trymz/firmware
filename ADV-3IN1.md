# Cardputer ADV + 3-in-1 CC1101 / NRF24L01 / LoRa module — Bruce firmware support

Working support for the **M5Stack Cardputer ADV** with the **3-in-1 CC1101 + NRF24L01 + LoRa**
module, for [Bruce firmware](https://github.com/BruceDevices/firmware) `dev`.

This is a patch series, not a fork of Bruce's direction: every change is scoped to the Cardputer
ADV and is inert on any other board.

---

## The wiring

| Signal | GPIO |
|---|---|
| SPI SCK / MISO / MOSI (shared with the SD card) | 40 / 39 / 14 |
| CC1101 CS / GDO0 | 15 / 13 |
| NRF24 CS / CE | **9 / 8** |
| LoRa CS / RST / DIO0 | 5 / 3 / 4 |
| SD card CS | 12 |
| TCA8418 keyboard SDA / SCL / INT | **8 / 9** / 11 |

The problem is visible in that table: **GPIO8 and GPIO9 are the keyboard I²C bus** (TCA8418, plus
the ES8311 audio codec on the same `Wire1`) **and** the nRF24 CE/CSN lines at the same time.

An ESP32-S3 pad can only route one signal at a time. The two roles have to be time-multiplexed.

---

## Why the usual patch does not work

The common approach (and what the module vendor ships) is:

```c
void setI2cPinsTooutput() {
    Wire1.end();
    pinMode(TCA8418_SDA_PIN, OUTPUT);
    pinMode(TCA8418_SCL_PIN, OUTPUT);
}
void setI2cPinsToI2c() { Wire1.begin(TCA8418_SDA_PIN, TCA8418_SCL_PIN); delay(5); }
```

called around every keyboard read. It fails in four ways:

1. **CSN is left driven LOW.** After `Wire1.end()` the pad is no longer owned by the I²C
   controller. `pinMode(9, OUTPUT)` attaches it to the GPIO output register, which was never
   written for that pin — so it defaults to **0**. GPIO9 is the nRF24 **CSN**. The radio is
   therefore selected *permanently* from the first keypress on, and its MISO (39) collides with
   the SD card and the CC1101 on the same bus. This is why CC1101 detection starts failing and
   why "an analyzer stops working" after touching the keyboard.
   `perimanClearPinBus()` in the Arduino core does not reset the pad's mode or its output
   register, so nothing restores it.
2. **No protection against concurrent access.** The audio codec writes to the same `Wire1`
   (`i2c_bulk_write(&Wire1, ES8311_ADDR, …)`) without going through those two functions. A codec
   write that lands while `Wire1` is ended is silently lost.
3. **No arbitration with the radio.** During the I²C transaction itself, SCL toggles at 400 kHz
   while CSN is on that same line: the nRF24's command decoder sees arbitrary bytes on MOSI and
   its register file is corrupted.
4. **`delay(5)` blocking** in the input task, on every key event.

The vendor's published binary sidesteps all of this by **removing the NRF24 Spectrum function**
rather than fixing the root cause. That is a deletion, not a fix.

Two further issues on a stock `dev` checkout, both independent of the multiplexing:

- `parkSpiSlaves()`-style boot code that drives every radio CS as a plain GPIO takes GPIO9 away
  from `Wire1` and **kills the keyboard**.
- Anything that logs from the input task overflows it: the input task stack is 4 KB and a single
  `vsnprintf` through `Serial.printf()` trips the stack canary (`Stack canary watchpoint
  triggered (InputHandler)`). Confirmed on hardware.

---

## What this patch does

### 1. A single arbiter owns GPIO8/9

`boards/m5stack-cardputer/adv_pin_mux.cpp` implements one state machine with two roles:

| Role | Pads |
|---|---|
| **I2C** | `Wire1` attached to 8/9. CSN/CE are high-Z; the bus pull-ups hold them HIGH, so CSN is deselected and CE does nothing because the radio is parked. |
| **Radio** | `Wire1` detached. 8/9 are push-pull GPIOs: CSN HIGH, CE LOW at every hand-over. |

- **Sticky ownership**: switching costs a controller teardown and re-install, so it happens only
  when the other side actually needs the pads — never once per sweep pass.
- **Defined rest state**: CSN is latched HIGH *before* the pad goes high-Z, so the radio is never
  selected while the SD card or the CC1101 is talking on the bus.
- **Config is re-applied after theft**: every I²C transaction clocks CSN, so the nRF24 register
  file is untrusted afterwards. The radio's owner re-applies its own profile when it sees
  `nrfConsumeConfigRestore()`.
- **Per-pass locking**: radio loops take the lock for exactly one measurement and drop it at the
  pass boundary. A keyboard read can never split a transfer, and Esc is serviced within one pass.
- **One decision point**: `Wire1.end()`/`begin()` appear only in the board hooks. Generic code
  calls `PinMuxI2CGuard` / `PinMuxRadioGuard` (RAII), which are weak no-ops on every other board.

Lock order, enforced by design: `inputLock` → arbiter → (I²C or SPI). `check()` is always called
outside a radio guard, so the order can never invert.

### 2. Pin defaults for the module

Set in `_post_setup_gpio()` through `applyBoardDefault()`, the mechanism `dev` uses to distinguish
compiled defaults from a user's `/brucePins.conf`:

| Bus | Pins |
|---|---|
| `CC1101_bus` | 40 / 39 / 14, CS 15, GDO0 13 |
| `NRF24_bus` | 40 / 39 / 14, CSN 9, CE 8 |
| `LoRa_bus` | 40 / 39 / 14, CS 5, RST 3, DIO0 4 |
| `GPS_bus` | moved to the Grove port (RX 1, TX 2) — 15/13 are the CC1101 now |

Everything is inside the `UseTCA8418` branch, i.e. only when the ADV keyboard controller answers.
A classic Cardputer keeps its original wiring.

### 3. Self-repair and self-check

- A stored configuration that cannot work (two peripherals on one chip select, or a chip select at
  `-1`, or a GPS left on the CC1101 pins) is repaired and persisted at boot.
- An unconditional one-line pin dump at boot, so "not found" has an immediate explanation.
- An I²C self-check right after chip-select parking, which is exactly the test the naive approach
  fails.
- The CC1101 is probed at boot and `rfModule` is set to it if the chip answers. The probe reads the
  VERSION register and rejects `0x00`/`0xFF`; the library's own `getCC1101()` only checks
  `VERSION > 0`, so a floating MISO passes for a chip.

Real output from the device:

```
[advpin] active: NRF24 CS=9 CE=8 share sys_i2c 8/9
[m5adv] pins: cc1101 cs=15 gdo0=13 | nrf24 cs=9 ce=8 | lora cs=5 rst=3 dio0=4 | sd cs=12 | sys_i2c 8/9 | gps 1/2 | mux=1
[advpin] I2C self-check after CS parking: ok
[m5adv] cc1101 probe: FOUND (version=0x14 rfModule=1)
[advpin] i2c->radio: Wire1 detached (owner=1 depth=0 ho=1 rst=0 to=0)
[nrf] begin ok, isChipConnected=1 CS=9 CE=8
```

### 4. Shared SPI bus discipline

`parkSpiSlaves()` deselects every configured radio CS before a module starts talking, driven from
`bruceConfigPins` (no hardcoded numbers), and **skips any pad currently lent to `Wire1`**. It is
called before the CC1101, the LoRa and the nRF24 are brought up.

### 5. Scope

Every change is one of:

- a new file under `boards/m5stack-cardputer/` or a generic hook in `src/core/`, or
- a two-line call in a generic module.

No other board changes behaviour. Verified: the patch applies cleanly to
`1603cf3c6d3472dfe4bf5af7f0dd2abdf82bcac7`.

---

## Build

Requires [PlatformIO](https://platformio.org/).

```sh
git clone --recursive https://github.com/BruceDevices/firmware.git
cd firmware
git checkout 1603cf3c6d3472dfe4bf5af7f0dd2abdf82bcac7
git submodule update --init --recursive
git apply /path/to/adv-3in1.patch

export PLATFORMIO_CORE_DIR=$PWD/.platformio
pio run -e m5stack-cardputer
```

Output: `.pio/build/m5stack-cardputer/firmware.bin`.

To produce a single image flashable at `0x0`:

```sh
esptool --chip esp32s3 merge-bin -o Bruce-m5stack-cardputer.bin \
    --flash-mode dio --flash-freq 80m --flash-size 8MB \
    0x0     .pio/build/m5stack-cardputer/bootloader.bin \
    0x8000  .pio/build/m5stack-cardputer/partitions.bin \
    0x10000 .pio/build/m5stack-cardputer/firmware.bin
```

Do **not** add `boot_app0.bin` at `0xe000`: `custom_8Mb.csv` has no `otadata` partition and those
8 KB would overwrite `nvs`.

### Verification

- Host unit tests for the arbiter logic (pins and I2C controller simulated): 352 assertions, clean
  under ThreadSanitizer and AddressSanitizer/UBSan.
- The adapted firmware boots in [emucard-adv](https://github.com/emu-commits/emucard-adv), reaching
  the main menu with the TCA8418 detected.

**Not proven here**: radio behaviour. No CC1101, nRF24 or LoRa is emulated, and the unit tests
exercise logic only. Real-module validation was done on physical hardware; the traces above come
from it.

---

## After flashing

`Config → System Config → Advanced → Factory Reset` once. Bruce reads `/brucePins.conf` **from the
SD card** when one is mounted, so a stale copy on the card overrides the compiled defaults. Delete
any `/brucePins.conf` at the root of the SD card.

The firmware repairs a contradictory stored configuration by itself, but a clean start avoids the
surprise.

---

## License

Bruce is distributed under the **GNU Affero General Public License v3.0**, and so is this patch.
Any binary you distribute from it must be accompanied by the corresponding source — that is the
point of the license, and it applies to everyone.

Portions of the RF engine come from [ProtoPirate](https://github.com/RocketGod-git/ProtoPirate)
(RocketGod), GPL-3.0, via Bruce.

## Credits

- [BruceDevices/firmware](https://github.com/BruceDevices/firmware) — the firmware this patches.
- [bmorcelli](https://github.com/bmorcelli) — author and maintainer of Bruce.
- [RocketGod](https://github.com/RocketGod-git) — ProtoPirate RF protocols.

Unofficial patch. Not endorsed by the Bruce maintainers.
