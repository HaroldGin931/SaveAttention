---
name: save-my-attention
description: Detect a USB M5Stack StopWatch, configure SaveAttention rules, build and flash firmware, and refine filters from saved feedback.
---

# save my attention

Use the SaveAttention checkout as the working directory. Read [AGENTS.md](../../AGENTS.md) for the three preference questions and rule syntax. Run commands on the computer that can see the watch's USB port. Use an ESP-IDF 5.5.5 environment for `esp32s3`, including its Python with `pyserial`. The [firmware guide](../../docs/firmware.md) links to toolchain setup.

## Find the watch and read feedback

Run `python tools/stopwatch_port.py`. Use the returned path in the commands below. If there is no candidate, ask the user to connect the watch by USB. If several candidates are present, identify the intended port before accessing it.

Run `python tools/export_feedback.py "$stopwatch_port"` on every invocation, including reconnects. Close a serial monitor that is holding the port and retry if the port is busy. A valid response, including `[]`, identifies the SaveAttention firmware. If the connected device provides no feedback protocol, confirm it is an M5Stack StopWatch C152 and check `python -m esptool --chip esp32s3 --port "$stopwatch_port" flash_id` for a 16 MB ESP32-S3 before a first install. A matching chip and USB ID alone can also belong to another ESP32-S3 board.

## Decide the rules

For initial setup, ask about apps, topics, and app-specific messages in the order in AGENTS.md. For a returning watch with marks, read the current rules and start with the feedback. Use `correct` samples as examples to keep and `wrong` samples as examples to reject. Ask about ambiguous cases one at a time. Check a representative positive and negative example with each proposed revision and continue the conversation until the user's intended boundary is clear.

Edit `main/notification_rules.json`. Keep any explicit app exclusions and the separate `title` and `message` inclusion rules when either field may match. Use POSIX extended regex syntax. When there is no requested rule change on a returning watch, report the feedback and finish without reflashing.

## Build, flash, and verify

On a first install, follow [the device backup steps](../../docs/firmware.md#backup-and-restore) before writing flash. Build and flash with the verified port and the project partition table.

```sh
idf.py -B build-stopwatch -D IDF_TARGET=esp32s3 -D SDKCONFIG=sdkconfig.esp32s3 build
idf.py -B build-stopwatch -D IDF_TARGET=esp32s3 -D SDKCONFIG=sdkconfig.esp32s3 -p "$stopwatch_port" flash
```

Check the flash verification result and run the USB exporter again after boot. Keep feedback and backups on the host and use the same USB export on later reconnects. If pairing is needed, have the user select **Harold's Stopwatch** in iPhone Bluetooth settings and allow notification sharing.
