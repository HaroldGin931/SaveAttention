# SaveAttention firmware

ESP-IDF v5.5.5 project for displaying notifications shared by an iPhone over BLE.

| Build target | Device | Output |
| --- | --- | --- |
| `esp32s3` | M5Stack StopWatch C152 | Regex-filtered notifications with time, date, app name, button navigation and vibration |
| `esp32` | Original Espressif DevKit | App ID, title, subtitle and body on USB serial |

The [ANCS component](../components/ancs_client/include/ancs_client.h) owns BLE pairing, service discovery, subscriptions and attribute decoding. The app registers one notification callback. Only the StopWatch output depends on the Espressif display BSP. Each output presents the text supplied by iOS.

The StopWatch uses a flash-resident bitmap font built from Noto Sans CJK SC 2.004 and Noto Emoji 3.002. It covers all 6,763 GB2312 Han characters, most of Basic Han and Extension A, and common monochrome emoji. Joined emoji can appear as separate symbols. The font sources and terms are recorded in the [CJK license](../main/fonts/OFL-noto-sans-cjk.txt) and [Emoji license](../main/fonts/OFL-noto-emoji.txt).

From the project root, run `python3 tools/check_font.py` to reproduce the font coverage check.

## PoC results

- The StopWatch received and displayed iPhone notifications over a bonded BLE connection after subscribing to both ANCS characteristics.
- The generated font covered all 6,763 GB2312 Han characters and all 11 display samples. A diagnostic build checked the compiled LVGL font on the StopWatch and found 20,976 of 20,992 Basic Han code points and 6,582 of 6,592 Extension A code points. The glyphs for `语` and `😊` were both present.
- The original ESP32 target compiled with the shared ANCS implementation and serial output. Its BLE link still needs a separate device test.
- The StopWatch screen displays the ANCS connection state. The font check can be run from the project when changing the font.
- The reconnection fix passed host checks for both callback orders and for closing a timed-out link. The updated image was flashed and verified. The USB serial console stopped responding during the post-flash reset check.
- An earlier build displayed notifications in response order. ANCS makes a best-effort report of existing notifications when a session starts, and replaying a batch could leave an older alert on screen. Serial logs include event order, the `PreExisting` flag, and the app identifier and date from the attribute response.
- One measured reconnect delivered 52 events, including 50 marked `PreExisting`. The app retrieved 18 dated responses, all for pre-existing notifications, and logged 34 skipped attribute requests when its queue filled. The sampled dates moved forward and backward in event order. The last displayed event was a pre-existing Luma notification, confirming that the UI can land on an older alert even while newer alerts are present.

## StopWatch notification history

- The watch keeps up to 64 matching notifications in PSRAM for the current ANCS connection and removes the oldest entry when capacity is exceeded. A reconnect starts a fresh history from the notifications iOS shares. Duplicate UIDs update the existing entry. The latest timestamp appears first, and entries without a timestamp follow dated entries.
- Single-click G2 (yellow) for the previous, older notification and G1 (blue) for the next, newer notification. Returning to the newest entry resumes following new notifications. Browsing older entries keeps the current selection when new entries arrive.
- Hold G1 (blue) for two seconds to mark the current notification as correct. Hold G2 (yellow) for three seconds to mark it as wrong. The ring fills clockwise from the top. The check or cross confirms the local save. Releasing early or moving to another notification during the hold cancels that gesture.
- The blue header shows pairing progress until ANCS is connected. When a notification is shown, the header combines its time, month-day, and app display name on one line, such as `14:30 · 12-05 · 微信`. The watch requests the display name from iOS via ANCS and caches it for the connection. While a name is unavailable, it shows `iPhone 通知`. Filtering continues to use the app identifier.
- Hold G1 and G2 together for five seconds to erase the watch's BLE bonds, clear its in-memory notification history, and restart in pairing mode. If the iPhone still shows a former name, forget that entry in Bluetooth settings before pairing with `Harold's Stopwatch`.
- A new ANCS Added event starts a 120 ms vibration if it passes the filter and is retained. Pre-existing notifications and updates to existing entries are silent. The pending attribute queue is 64 entries to accommodate the startup burst observed above.
- On the C152, the updated build booted and reconnected to the iPhone. It retrieved all 49 pre-existing events in that session and kept the most recent dated notification selected. This batch triggered zero vibration pulses. The device log confirmed navigation to older notifications and back to `1/49`. The host-side checks exercised ordering, deduplication, selection, eviction and reconnect.
- An initial build rebooted when it attempted to set the M5IOE1 motor output level while the pin was an input. The driver requires configuring the output direction first. The corrected image was flashed and verified in USB download mode.

## Notification rules

Start a new project chat to configure notification preferences with [AGENTS.md](../AGENTS.md). The agent asks which apps to include or exclude, which topics to follow, and which messages within each app matter. Use the contact names shown in the app's notifications. The agent edits [main/notification_rules.json](../main/notification_rules.json). Build and flash the StopWatch firmware to apply changes.

- The `exclude` array blocks notifications first. The first matching entry in `include` supplies the `category` recorded in the serial log. Notifications stay off the watch unless an inclusion rule matches and the exclusions pass.
- Each rule accepts POSIX extended regexes for `app_id`, `title`, `subtitle` and `message`. All fields specified in a rule must match. A `pattern` applies to any one of these fields. The earlier array of `category` and `pattern` rules still loads as an inclusion list. Matching ignores case, uses `|` for alternatives, and treats `\\.` in JSON as a literal dot in the regex.
- For a contact rule, use the name that appears in the app's notification. ANCS passes notification display text, which can omit the name when previews are hidden.
- A malformed rules file leaves the watch in its empty notification state. The startup log reports which list failed to load.

Host checks passed for exact contact names, app IDs, ad exclusions, malformed rules, and the earlier rule format. On the StopWatch, the flashed build loaded three exclusions and two inclusions and began BLE advertising.

The sentiment PoC is currently disabled. Its model and training script remain available in the project.

## Review notification feedback

The watch stores the eight most recent labeled notifications in flash. Marking the same notification again replaces its previous label. Feedback survives a restart and a Bluetooth pairing reset. It includes the notification's app, text, date and matched rule category.

Close the serial monitor before running the exporter from the ESP-IDF Python environment.

```sh
python tools/export_feedback.py "$stopwatch_port"
```

Use the exported JSON with the rules in effect when the samples were marked. Correct matches are positive examples, and wrong matches show which notifications should have been filtered.

Host checks exercised both hold thresholds, arc progress, canceling a hold, and replacing or evicting saved feedback. The flashed StopWatch returned an empty feedback list over USB before any notifications were marked.

## Build

Use ESP-IDF 5.5.5 and its Python environment. For installation and activation on macOS or Linux, follow the [ESP-IDF setup guide](https://docs.espressif.com/projects/esp-idf/en/release-v5.5/esp32s3/get-started/linux-macos-setup.html). Run from the project root.

```sh
idf.py -B build-stopwatch -D IDF_TARGET=esp32s3 -D SDKCONFIG=sdkconfig.esp32s3 build
idf.py -B build-esp32 -D IDF_TARGET=esp32 -D SDKCONFIG=sdkconfig.esp32 build
```

## First notification

1. Connect the StopWatch via USB. Find its serial port, then flash the StopWatch build and open the monitor. Back up the device first if installing for the first time.

   ```sh
   stopwatch_port="$(python tools/stopwatch_port.py)"
   idf.py -B build-stopwatch -D IDF_TARGET=esp32s3 -D SDKCONFIG=sdkconfig.esp32s3 -p "$stopwatch_port" flash monitor
   ```

2. On the iPhone, open **Settings → Bluetooth**, connect to **Harold's Stopwatch**, and allow notification sharing. The monitor prints `ANCS ready` after both subscriptions succeed.
3. Receive an iPhone notification that matches a rule. The watch shows the time, date and app name above the notification text that iOS supplies. The monitor reports the matched event number and category.

For the original ESP32, use `build-esp32`, `IDF_TARGET=esp32`, `SDKCONFIG=sdkconfig.esp32`, and that board's USB UART port in the flash command. Pair with **ANCS-PoC** to read the notification in the monitor.

## Backup and restore

Save the 16 MB factory image and its SHA-256 checksum in `backups/` before flashing a new watch. Set `stopwatch_port` to the verified USB port and `stopwatch_backup` to the backup directory for this device. Restoring the image overwrites the watch's current firmware and settings.

```sh
mkdir -p backups
stopwatch_backup="$(mktemp -d backups/stopwatch.XXXXXX)"
python -m esptool --chip esp32s3 --port "$stopwatch_port" --after watchdog_reset read_flash 0x0 0x1000000 "$stopwatch_backup/flash.bin"
python -m esptool --chip esp32s3 --port "$stopwatch_port" verify_flash 0x0 "$stopwatch_backup/flash.bin"
(cd "$stopwatch_backup" && shasum -a 256 flash.bin > SHA256SUMS)
```

To restore that device's backup, run the following commands.

```sh
cd "$stopwatch_backup"
shasum -a 256 -c SHA256SUMS
python -m esptool --chip esp32s3 --port "$stopwatch_port" --baud 921600 write_flash 0x0 flash.bin
python -m esptool --chip esp32s3 --port "$stopwatch_port" verify_flash 0x0 flash.bin
```
