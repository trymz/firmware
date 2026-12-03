# Flashing

Image: **`Bruce-m5stack-cardputer.bin`** — write it at address **`0x0`**.
SHA-256: `44609957ce47ecf5b966f05bb40777a1f27e4fcc77dcccadd625ed83d859987f`

## Via M5Launcher (easiest)

1. Copy the `.bin` to the SD card.
2. M5Launcher → **Install** on that file.
3. Let it reboot.

M5Launcher reads the partition table at `0x8000`, recognises `AA 50 01`, and treats the file as a
full image. It also re-partitions the device, so the running firmware will use the Launcher's
partition layout rather than the one in `custom_8Mb.csv` — expected behaviour.

## Via esptool

Back up the current flash first (8 MB):

```sh
esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 read_flash 0 0x800000 backup-8mb.bin
```

Enter download mode: **hold G0, press and release RST, release G0**.

```sh
esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 write_flash 0x0 Bruce-m5stack-cardputer.bin
```

The image writes bootloader, partition table and application, and **erases `nvs`**
(`0x9000`–`0xF000` is `0xFF` in the image). `spiffs` and the SD card are untouched.

## Then: Factory Reset, once

`Config → System Config → Advanced → Factory Reset`.

Bruce stores pins in `/brucePins.conf`, and **reads it from the SD card when one is mounted**. A
stale copy at the root of the card overrides the compiled defaults. Delete it if it exists.

## What you should see on the USB serial console (115200 baud)

```
[advpin] active: NRF24 CS=9 CE=8 share sys_i2c 8/9
[m5adv] pins: cc1101 cs=15 gdo0=13 | nrf24 cs=9 ce=8 | lora cs=5 rst=3 dio0=4 | sd cs=12 | sys_i2c 8/9 | gps 1/2 | mux=1
[advpin] I2C self-check after CS parking: ok
[m5adv] cc1101 probe: FOUND (version=0x14 rfModule=1)
[nrf] begin ok, isChipConnected=1 CS=9 CE=8
```

If `I2C self-check` says `FAILED`, the keyboard bus did not survive chip-select parking — please
open an issue with the full boot log.

If `cc1101 probe` says `NOT FOUND (version=0xFF)`, the chip is not answering on CS=GPIO15: check
`/brucePins.conf` and the module seating before suspecting the firmware.
