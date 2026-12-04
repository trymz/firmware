# Technical analysis — why the usual approach fails, and what replaced it

Companion to the [README](README.md). This is the reasoning behind the patch, with the code paths
that justify each decision.

---

## 1. The constraint

GPIO8 and GPIO9 must be, at different times:

- **SDA / SCL** of `Wire1`, carrying the TCA8418 keyboard controller (0x34) and the ES8311 audio
  codec (0x18) — both confirmed present on a real device by the boot-time I²C scan;
- **CE / CSN** of the nRF24L01.

An ESP32-S3 pad routes a single signal. There is no configuration that makes both true at once. Any
solution is a **time multiplexer**; the only question is who arbitrates, in what order, and with
which pad levels.

---

## 2. Why `Wire1.end()` + `pinMode(…, OUTPUT)` fails

The commonly published approach:

```c
void setI2cPinsTooutput() {          // after each key read
    Wire1.end();
    pinMode(TCA8418_SDA_PIN, OUTPUT);
    pinMode(TCA8418_SCL_PIN, OUTPUT);
}
void setI2cPinsToI2c() {             // before each key read
    Wire1.begin(TCA8418_SDA_PIN, TCA8418_SCL_PIN);
    delay(5);
}
```

### 2.1 CSN is left driven LOW

`TwoWire::end()` → `i2cDeinit()` → `perimanClearPinBus()`. In the Arduino core,
`perimanClearPinBus()` is `perimanSetPinBus(pin, ESP32_BUS_TYPE_INIT, …)`, which only updates the
peripheral-manager bookkeeping: it does **not** reset the pad's GPIO mode, and it does not touch the
output register.

So `pinMode(9, OUTPUT)` attaches GPIO9 to a GPIO output register that was **never written**. Its
reset value is 0. GPIO9 is **CSN**. From the first keypress on, the nRF24 is selected permanently,
driving MISO on a bus shared with the SD card and the CC1101. Two slaves on MISO at once is how
`getCC1101()` starts returning garbage and CC1101 detection collapses.

The same applies to CE on GPIO8, which is also pulled around by SDA traffic.

### 2.2 It races the codec

`_setup_codec_speaker()` / `_setup_codec_mic()` call `i2c_bulk_write(&Wire1, ES8311_ADDR, …)`
without going through those two helpers. A codec write that lands while `Wire1` is ended is silently
lost, or drives a bus a slave is mid-way through.

### 2.3 It gives no arbitration

During the I²C transaction itself, SCL toggles at 400 kHz. CSN sits on that line, so the nRF24
command decoder sees arbitrary bytes on MOSI for the whole key read. `CONFIG`, `RF_CH`, `EN_AA` can
all be rewritten by a keystroke.

### 2.4 It blocks

`delay(5)` inside the input task, on every key event.

---

## 3. Two more defects found on hardware, unrelated to the multiplexing

### 3.1 Boot-time chip-select parking killed the keyboard

Parking every radio CS as a plain GPIO at boot (`pinMode(cs, OUTPUT); digitalWrite(cs, HIGH)`)
included CSN on GPIO9, which at that moment **is SCL**. Taking the pad away from `Wire1` removes the
clock: the TCA8418 stops answering and no key ever arrives, while the display still boots.

Fix: the arbiter is armed *before* parking, and parking skips any pad currently lent to `Wire1` —
when I²C owns the pads, the pull-ups already hold CSN HIGH, which is the "deselected" state.

### 3.2 The input task stack overflowed

```
Debug exception reason: Stack canary watchpoint triggered (InputHandler)
```

Decoded with `addr2line`:

```
__ssprint_r / _svfprintf_r     ← newlib
  ← Print::printf
  ← trace()                    adv_pin_mux.cpp
  ← acquire()
  ← boardPinMuxAcquireI2C()
  ← PinMuxI2CGuard::PinMuxI2CGuard()   ← InputHandler
  ← taskInputHandler()
```

The input task gets 4 KB (`INPUT_HANDLER_TASK_STACK_SIZE`). A single `vsnprintf` through
`Serial.printf()` is enough to overflow it. Two consequences, both applied:

- **no `Serial` output of any kind from the input task**;
- the ADV stack is raised to 6 KB, because the TCA8418 path (`keyStroke` vectors, key-repeat
  bookkeeping) is heavier than the classic Cardputer's matrix scan.

The same defect existed for the radio side: parking the nRF24 called `stopListening()` /
`powerDown()` — SPI transfers — from the input task, while the owner task (jammer, mousejack,
spectrum) was doing its own transfers on the same bus. Two tasks interleaving sequences inside one
SPI driver. That is what made *every* NRF24 function reset the board as soon as a key was processed.

---

## 4. The arbiter

`boards/m5stack-cardputer/adv_pin_mux.cpp`, one state machine, two roles:

| | I2C | Radio |
|---|---|---|
| `Wire1` | attached to 8/9 | detached |
| CSN | high-Z, held HIGH by the pull-ups → deselected | output, HIGH |
| CE | high-Z, held HIGH by the pull-ups, radio parked so it has no effect | output, LOW (standby-I) |

### Invariants

- **CSN is latched HIGH before the pad goes high-Z.** The very first step of handing the pads back
  is `digitalWrite(CSN, HIGH)`, *then* `pinMode(CSN, INPUT)`. The radio can never be left selected.
- **Ownership is sticky.** A switch costs a controller teardown and re-install, so it happens only
  when the other side needs the pads, not once per sweep pass.
- **Per-pass locking.** Radio loops take the lock for one measurement and release at the boundary.
  A keyboard read cannot split a transfer; Esc is serviced within one pass.
- **The I²C side never touches the radio's bus.** `nrfPinMuxPark()` is empty by design. Leaving the
  chip powered is harmless: CE sits on SDA, the pull-ups hold it HIGH, and the owner re-applies its
  profile when it gets the pads back (`nrfConsumeConfigRestore()`).
- **Recursion is per task.** The mutex is recursive, so a nested guard is free; another task
  blocks. A previous version tested a global depth counter *before* taking the mutex — a data race
  that ThreadSanitizer caught, and that let two tasks believe they owned the pads.
- **Failure is reported, not ignored.** `PinMuxI2CGuard::ok()` is false if the pads could not be
  obtained; callers skip the access instead of driving pins they do not own.

### Lock order

```
inputLock  →  arbiter mutex  →  (I²C transaction or SPI burst)
```

Never the other way. This is why the radio loops call `check(EscPress)` **outside** their guard,
and why the host tests include a case that runs radio, keyboard and audio threads for 1.2 s and
asserts zero lock inversions and zero timeouts.

---

## 5. Scope

Every change is either a new file under `boards/m5stack-cardputer/` or `src/core/`, or a two-line
call in a generic module. The board hooks are weak no-ops elsewhere, and all pin defaults live
inside the `UseTCA8418` branch, so a classic Cardputer keeps its original wiring and no other board
is affected.

---

## 6. Verification

| What | How | Result |
|---|---|---|
| Arbiter logic | host tests, pins and I²C controller simulated | 352 assertions pass, 10/10 runs |
| Data races | `-fsanitize=thread` | clean |
| Memory/UB | `-fsanitize=address,undefined` | clean |
| Boot | emucard-adv, unchanged and patched firmware | reaches main menu, TCA8418 found |
| Patch application | `git apply --whitespace=error` on `1603cf3c` | clean |
| Hardware | physical Cardputer ADV | boot, keyboard, SD, CC1101 analyzers, NRF24 functions |
| Hardware | physical Cardputer ADV | **LoRa — works** |

Every radio on the module has now been exercised on real hardware. The emulator was used for
startup regressions only; it emulates no radio at all, so none of the radio results above come
from a simulation.

---

## 7. RAM — what this board has, and what it does not

The Cardputer ADV is built on the **Stamp-S3A**, whose MCU is an **ESP32-S3FN8**: 8 MB of QSPI
flash and **no PSRAM** ([M5Stack specification](https://docs.m5stack.com/en/core/Cardputer-Adv)).
The firmware says so at every boot:

```
[PSRAM] init=0 found=0 total=0 free=0 | internal free=... largest=...
```

and therefore:

```
PSRAM: not present on this board,
RAM: [Free: 47440, max alloc: 27636]
```

`max alloc` — the largest **contiguous** block — is what decides whether a buffer can be allocated,
not the free total. It is the origin of both failures seen in the console log.

### 7.1 Microphone → Spectrum (fixed)

`mic_test_one_task()` allocated a full 230×125 RGB565 frame: **57,500 B in one block**. That cannot
be satisfied on this board, so the screen showed `Error alloc drawing frameBuffer` / `Not Enough
RAM` and the spectrum never started.

The renderer now pushes the picture in bands: a 16-row buffer (7,360 B), halved on allocation
failure down to a single row (460 B). Boards with PSRAM keep the full-frame path. The banded output
is **byte-identical** to the old renderer — a host test compares both over 4 panel sizes × 5 band
heights × 201 scroll positions (171,201,750 pixels, all equal).

### 7.2 JavaScript interpreter (a hardware limit, with numbers)

`SyntaxError: not enough memory` at a line of `App Store.js` or `calculator_t-embed.js` is the
JavaScript arena running out. mquickjs reports an exhausted arena as a syntax error at whatever
line the parser had reached, which reads like a bug in the script.

Two measurements, kept separate because they do not carry the same weight:

**On this board (32-bit Xtensa, the real target).** The device log shows `browser_bruce.js` running
with a 19,444 B arena, and `App Store.js` failing with the same arena. The big script is out of
reach for certain, whatever the exact byte count.

**On a 64-bit host build of the same engine** (the project's own mquickjs, stock stdlib, scripts from
`sd_files/interpreter/`):

| Script | Size | Fails at arena | Runs from |
|---|---|---|---|
| `browser_bruce.js` | 5,328 B | 14,336 B | 16,384 B |
| `calculator_t-embed.js` | 9,245 B | 23,552 B | 24,064 B |

These are an **upper bound** for the firmware: on a 64-bit host a `JSValue` is 8 bytes, on the
32-bit ESP32-S3 it is 4 (`mquickjs.h` only defines `JS_PTR64` when `INTPTR_MAX >= INT64_MAX`). So
the true 32-bit cost is lower by an amount this host VM cannot measure here — `calculator_t-embed.js`
is borderline, not proven impossible.

What is certain is the arena cap: `largest block − 8,192 B`, i.e. **19,444 B** at best on this board
(27,636 B largest). The interpreter prints it now:

```
[js] arena=19444 B script=9245 B free=47440 largest=27636 psram=0
```

If a script fails, the engine says *"Not enough RAM for this script — This board has no PSRAM. Use a
smaller script."* instead of a fake syntax error at a line number. Running a borderline script right
after a reboot, when the heap is least fragmented, gives it the largest arena the board can offer.

### 7.3 Console noise removed

* `UART pins not configured` — printed by `nrf_setMode()` whenever no UART pins are set, which is
  the normal case for an SPI nRF24. It is now a debug-level message.
* `Warning: SX1262 selected but BUSY pin is not configured` — the 3-in-1 module does not route the
  SX1262 BUSY line. RadioLib then waits a fixed 50 ms per SPI command instead of polling the pin.
  The message now says exactly that instead of sounding like a fault.

### 7.4 What did not change

No feature was disabled, no library version was touched, and the pin arbiter is untouched. The
`memory_type` build option already matched the hardware (`qio_qspi`, no PSRAM chip); the board is
simply not PSRAM-equipped.
