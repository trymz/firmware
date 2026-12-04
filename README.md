# Cardputer ADV — 3-in-1 CC1101 / NRF24L01 / LoRa module

Working support for the **M5Stack Cardputer ADV** with the 3-in-1 sub-GHz / 2.4 GHz module, for
[Bruce firmware](https://github.com/BruceDevices/firmware) **`dev`**.

![M5Stack Cardputer ADV with the 3-in-1 CC1101 + NRF24L01 + LoRa module](media/adv-3in1/module-3in1.jpg)

---

## Where this comes from

The module is sold with a firmware and a written guide by **JosephCGS**:

> [JosephCGS/Cardputer-ADV-CC1101-NRF24L01-LoRa](https://github.com/JosephCGS/Cardputer-ADV-CC1101-NRF24L01-LoRa)

That repository is the starting point of this work and the only public documentation of the wiring.
It is acknowledged here as such.

It was not usable as-is, for reasons that are not a matter of opinion:

| | JosephCGS repo | this repo |
|---|---|---|
| Firmware base | Bruce **1.16.1** (the `.bin` is named `Bruce1.16.1--m5stack-cardputer.bin`), with `.exe` installers | Bruce **`dev`**, i.e. `1.17`+35 commits |
| Pin configuration | `-DCC1101_SS_PIN`, `-DNRF24_CE_PIN`, `-DTCA8418_*` in the `.ini` — **these no longer exist** in `dev`, replaced by `bruceConfigPins` + `applyBoardDefault()` | uses the current mechanism |
| Source code | **none published** | complete, this branch |
| Updates | none | tracks `dev` |
| NRF24 Spectrum | **removed** from the build | works |
| GPIO8/9 sharing | `Wire1.end()` + `pinMode(…, OUTPUT)` around each key read | one arbiter, see below |

Two consequences follow directly from that table:

1. **The guide describes an API that is gone.** In `dev` the pins are no longer `-D` macros but
   fields of `bruceConfigPins`, applied from `_post_setup_gpio()` through `applyBoardDefault()`.
   Copying the `.ini` block from the guide does nothing on `dev`.
2. **The GPIO8/9 handling leaves CSN driven LOW**, which selects the nRF24 permanently and collides
   its MISO with the SD card and the CC1101 on the shared bus. Removing the Spectrum function is a
   way to hide that symptom, not to fix it. The analysis is in [ADV-3IN1.md](ADV-3IN1.md).

So this repository was built **from the `dev` branch**, not from the guide, and every function is
kept — including the ones the vendor build had to drop.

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

The problem is in that table: **GPIO8 and GPIO9 are the keyboard I²C bus** (TCA8418, plus the
ES8311 codec on the same `Wire1`) **and** the nRF24 CE/CSN lines. An ESP32-S3 pad routes one signal
at a time, so the two roles have to be time-multiplexed.

## What this patch does

- **One arbiter owns GPIO8/9.** Two roles: `I2C` (Wire1 attached, CSN/CE high-Z and pulled HIGH by
  the bus, radio parked) and `Radio` (Wire1 detached, CSN HIGH / CE LOW, driven by RF24). Ownership
  is sticky, so switching only happens when the other side actually needs the pads.
- **Defined rest state.** CSN is latched HIGH *before* the pad goes high-Z, so the radio is never
  selected while the SD card or the CC1101 is talking.
- **Per-pass locking.** Radio loops hold the pads for exactly one measurement and release at the
  pass boundary: a keyboard read never splits a transfer, and Esc is serviced within one pass.
- **Config re-applied after theft.** I²C clocking corrupts the nRF24 register file, so the radio's
  owner re-applies its profile when it gets the pads back.
- **No SPI from the I²C side.** Parking never calls into the RF24 driver from the input task: that
  was two tasks interleaving transfers on one bus, and it crashed.
- **Module pin defaults** via `applyBoardDefault()`, inside the TCA8418 branch only, so a classic
  Cardputer is untouched. GPS moves off 15/13 (the CC1101 pins) to the Grove port.
- **Self-repair and self-check.** A stored configuration that cannot work is repaired and persisted;
  the boot log prints the pins actually in use and an I²C self-check; the CC1101 is probed and
  selected automatically.
- **No `Serial` from the input task.** It has 4 KB of stack and a single `vsnprintf` overflows it.

Real output from the device:

```
[advpin] active: NRF24 CS=9 CE=8 share sys_i2c 8/9
[m5adv] pins: cc1101 cs=15 gdo0=13 | nrf24 cs=9 ce=8 | lora cs=5 rst=3 dio0=4 | sd cs=12 | sys_i2c 8/9 | gps 1/2 | mux=1
[advpin] I2C self-check after CS parking: ok
[m5adv] cc1101 probe: FOUND (version=0x14 rfModule=1)
[advpin] i2c->radio: Wire1 detached (owner=1 depth=0 ho=1 rst=0 to=0)
[nrf] begin ok, isChipConnected=1 CS=9 CE=8
```

## Independent build check

This branch was compiled by **Bruce's own CI**, on a clean runner, with no local state: all board
jobs ran, `Build m5stack-cardputer` passed (`Run Compile: success`), and the 76 other boards
compiled too — so the patch is confirmed not to break any other target.

<https://github.com/trymz/firmware/actions/runs/47182934779>

One job failed in that run — `Update Placeholders`, the step that rewrites release notes; it needs
the upstream repository's secrets and is meaningless on a fork.

Because that workflow also publishes a release for every tag (rewriting its title and assets), this
fork no longer triggers it on tags. To re-run the full compile check after an update, use
**Actions → Build and Push Releases → Run workflow** on this branch: it compiles every board and
leaves releases untouched.

## Quick start

```sh
git clone --recursive https://github.com/BruceDevices/firmware.git
cd firmware
git checkout 1603cf3c6d3472dfe4bf5af7f0dd2abdf82bcac7
git submodule update --init --recursive
git apply /path/to/adv-3in1.patch
PLATFORMIO_CORE_DIR=$PWD/.platformio pio run -e m5stack-cardputer
```

Or just use `build.sh` from the release, which does all of it and merges the image.

Then flash the merged image at `0x0` and run **one** `Config → System Config → Advanced → Factory
Reset` — Bruce reads `/brucePins.conf` **from the SD card** when one is mounted, so a stale copy
overrides the compiled defaults.

Full details: [ADV-3IN1.md](ADV-3IN1.md) (failure analysis, design) and [FLASH.md](FLASH.md).

## Status — what is and is not proven

Verified on real hardware, on the module itself: **all three radios work** — CC1101 detection and
its analyzers, NRF24 Spectrum / Jammer / MouseJack, and **LoRa**. Boot, keyboard, SD card, and
switching from one radio to another without rebooting are verified as well.

Verified off-hardware: the arbiter logic has host unit tests (352 assertions, clean under
ThreadSanitizer and AddressSanitizer/UBSan), and the firmware boots in
[emucard-adv](https://github.com/emu-commits/emucard-adv) to the main menu.

The emulator validates startup only: no CC1101, nRF24 or LoRa is emulated there. The radio results
above come from physical hardware, not from a simulation.

## RAM on this board

The Cardputer ADV has **no PSRAM** (ESP32-S3FN8: 8 MB flash, no PSRAM chip). Two consequences,
measured rather than guessed:

* the microphone spectrum used to abort on a 57 KB single allocation — it now renders in bands and
  works;
* the JavaScript interpreter runs small scripts but not large ones: `browser_bruce.js` ran on the
  device with a 19 KB arena, the App Store script did not. `calculator_t-embed.js` is borderline —
  its 24 KB figure is a 64-bit host measurement and this board caps the arena near 19 KB. The
  engine now says so explicitly instead of printing a fake syntax error.

Numbers and method: [ADV-3IN1.md](ADV-3IN1.md#7-ram--what-this-board-has-and-what-it-does-not).

## License

Bruce is distributed under the **GNU Affero General Public License v3.0**, and so is this branch.
Anyone distributing a binary built from it must also make the corresponding source available. That
is the point of the license, and it applies to everyone — including vendors who ship a modified
firmware.

## Credits

- [BruceDevices/firmware](https://github.com/BruceDevices/firmware) — the firmware this patches.
- [bmorcelli](https://github.com/bmorcelli) — author and maintainer of Bruce.
- [RocketGod](https://github.com/RocketGod-git) — ProtoPirate RF protocols, shipped in Bruce.
- [JosephCGS](https://github.com/JosephCGS/Cardputer-ADV-CC1101-NRF24L01-LoRa) — the wiring
  documentation this work started from, and the module itself.

Unofficial patch. Not endorsed by the Bruce maintainers.
