#pragma once

// Board hooks for boards whose sys_i2c pads are physically shared with a radio's CE/CSN lines
// (M5Stack Cardputer ADV wired with a 3-in-1 CC1101 + NRF24L01 + LoRa module is the only one so
// far). On such a board the two roles must be time-multiplexed, and every user of either side has
// to go through the board's arbiter.
//
// Every board that doesn't need this leaves the weak implementations in pin_arbiter.cpp in place:
// the guards below then cost one call each and do nothing else. No generic code needs to know
// which board it was compiled for.

// Atomic acquire/release of the shared pads, in one of the two roles. Recursive for the same task.
bool boardPinMuxAcquireI2C(); // false when the pad could not be obtained in time
void boardPinMuxReleaseI2C();
bool boardPinMuxAcquireRadio();
void boardPinMuxReleaseRadio();

// True when the board actually routes these hooks to an arbiter.
bool boardPinMuxActive();

// Dumps the board's arbiter state on the serial console. Weak no-op by default. Call it only from
// a task with a normal stack (loopTask), never from the 4 KB input task: a Serial.printf there
// overflows the stack and resets the board.
void boardPinMuxReport();

// True when it is safe for the generic bus recovery (checkAndRecoverSysI2CBus) to end()/begin()
// the sys I2C controller. A board that multiplexes the pads must refuse it while the radio owns
// them, otherwise the bit-bang would fight the radio.
bool boardPinMuxI2CAllowed();

// RAII wrappers. One instance per unit of work: one I2C transaction, or one radio burst/pass.
// A radio guard must not span a call to check() - see the lock order in PLAN.md.
struct PinMuxI2CGuard {
    PinMuxI2CGuard() : ok_(boardPinMuxAcquireI2C()) {}
    ~PinMuxI2CGuard() {
        if (ok_) boardPinMuxReleaseI2C();
    }
    bool ok() const { return ok_; }
    PinMuxI2CGuard(const PinMuxI2CGuard &) = delete;
    PinMuxI2CGuard &operator=(const PinMuxI2CGuard &) = delete;

  private:
    bool ok_;
};

struct PinMuxRadioGuard {
    PinMuxRadioGuard() : ok_(boardPinMuxAcquireRadio()) {}
    ~PinMuxRadioGuard() {
        if (ok_) boardPinMuxReleaseRadio();
    }
    bool ok() const { return ok_; }
    PinMuxRadioGuard(const PinMuxRadioGuard &) = delete;
    PinMuxRadioGuard &operator=(const PinMuxRadioGuard &) = delete;

  private:
    bool ok_;
};
