# Orhid

<img src="brand/orhid-icon.svg" width="120" alt="The Orhid logo: an orchid with petals made of keys and a computer mouse at its center">

Orhid is short for Open Remote Human Interface Device. It was called RemoteHID up to version 1.3.62.

Firmware that turns an ESP32-S3 board into a USB keyboard and mouse controlled from a browser over Wi-Fi. There is no app to install on the phone or the computer. Pictures and an overview are at [byaleksander.com/orhid](https://byaleksander.com/orhid/).

## Boards

| PlatformIO environment | Board |
|---|---|
| `esp32-s3-n16r8` (default) | ESP32-S3 N16R8, 16 MB flash |
| `esp32-s3-supermini` | ESP32-S3 SuperMini, 4 MB flash |

Connect the board's native USB port to the computer that should receive input. On the N16R8 the serial console is on the separate UART port. On the SuperMini it shares the native port, so the controlled computer can read what is printed there.

The SuperMini runs hot, so extra cooling is advised: add a small heatsink and don't close the board into a tight case without airflow. Settings shows the chip's temperature.

## BIOS and boot menus

The keyboard and mouse use the USB boot protocol, so they work in a BIOS or UEFI setup and in boot menus, before any system loads. Whether the mouse works there depends on the computer; the keyboard is enough. If the USB port loses power when the computer is off, the board has to start and your phone has to reconnect before you can press a key, which may be too late for the BIOS prompt. A restart usually keeps the port powered.

## Build and flash

With [PlatformIO](https://platformio.org) installed:

```
cd firmware
pio run                 # build
pio run -t upload       # flash over the UART port
```

`firmware/tools/embed_web.py` runs before every build and packs `firmware/data/` into `firmware/src/WebFiles.cpp`. Edit the pages in `firmware/data/`, never that generated file. `firmware.bin` contains the whole web UI, so no filesystem image is needed.

## Updates from GitHub

In Settings, "Check GitHub for updates" looks at the latest release of `ORHID_REPO` (set in `firmware/include/Config.h`) and offers it if it is newer. The device downloads it itself, so it must be on a Wi-Fi network with internet, not only on its own hotspot. Saved networks and passwords survive an update. A failed or interrupted download changes nothing.

This repository is public, so no key is needed. If you point `ORHID_REPO` at a private copy, each device needs a GitHub key: on GitHub, create a fine-grained personal access token limited to this one repository, with "Contents: Read-only" and nothing else, and save it in Settings. The key is sent to the device over plain HTTP and stored in its flash. Anyone who reads either can read the repository, source included, until you revoke the key.

To publish, raise `ORHID_VERSION`, commit, then push a tag with the same version:

```
git tag v1.4.2
git push origin main v1.4.2
```

`.github/workflows/release.yml` builds both boards and publishes the release. Files must be named `orhid-<environment>.bin` if you attach them by hand.

You can also upload a firmware file from Settings, without GitHub. Use the one for your board: the device doesn't check that it matches.

## Moving from RemoteHID

Boards on 1.3.62 or older don't look for updates here. Download the file for your board from [Releases](https://github.com/astyrcz/Orhid/releases) and upload it once from Settings. After that, updates come from this repository. Saved networks, passwords and the GitHub key stay. Three things change:

- The hotspot is called `Orhid`, unless you had chosen your own name. Its password stays the same, but phones have to join it again.
- The address is `http://orhid.local`. `remotehid.local` no longer works.
- Remove the old Home Screen icon and add the page again to get the new name and logo.

## First start

1. Open the serial console at 115200 baud. A new or erased device prints a random hotspot password and a random sign-in token.
2. Join the `Orhid` hotspot and open `http://10.10.10.10`.
3. Sign in with the token, then set your own app password and hotspot password in Settings.
4. Join your router from the Network menu. The hotspot turns off shortly after the device connects, and comes back if the router is lost. The panel is then at `http://orhid.local` or the device's LAN address.

Releases before 1.3.57 made the first password from the MAC address, which anyone nearby can see. An update keeps such a password so you are not locked out, and the Network menu asks you to change it.

## Phone and tablet

Touch screens show only the trackpad, a strip of computer keys and the system keyboard. On the strip, the keyboard key shows or hides the system keyboard and the sliders key opens Network, Settings, Log and About. Tap a modifier to apply it to the next key, or hold it. Settings > Screen switches between this and the desktop layout.

Settings > Controlled computer picks macOS, Windows or Linux, and the keys follow. A Mac gets Option, Command and F13 to F15; Insert, Print Screen, Menu and Num Lock appear only for Windows and Linux.

Polish letters typed on the system keyboard are sent as right Alt plus a letter, so the computer must use the "Polish (Programmers)" layout on Windows or Linux, or "Polish" on a Mac. With another layout they come out as other characters or shortcuts. Other accented letters are not sent.

In Safari, Share > Add to Home Screen opens the panel without the browser's bars.

## Paste

The Paste tab (the clipboard key on the strip) types a text on the computer. Pasting starts it at once, at up to 500 characters per second. Pick a slower speed if a program loses letters. A few things to know:

- The computer receives key presses, so a new line is Enter, and editors may add their own indentation or brackets.
- Caps Lock must be off, and the keyboard layout must be US or a Polish one described above. On the Windows Polish layout, `~` followed by a letter turns into an accented letter.
- Curly quotes and long dashes become plain ones. Text with characters that have no key, such as emoji, waits until you confirm leaving them out.
- Typing stops if the page loses its connection or the computer goes to sleep. Up to 1,500 characters already sent may still be typed before a lost connection is noticed.

## Security limits

- The panel works on the hotspot and on your LAN, over plain HTTP. Anyone able to read that network's traffic can read the password and keystrokes.
- Passwords are stored unencrypted in flash unless you enable ESP32 flash encryption yourself.
- To erase everything, use Settings or send `factory-reset CONFIRM` on the serial console. New random passwords are then printed on the console.

## Control

- WebSocket `/ws/hid`. The first text frame must be `{"type":"auth","token":"..."}`. One browser has control at a time. The newest sign-in wins, and a replaced page takes control back only when it is used.
- HTTP `/api/...` with `Authorization: Bearer <password>`.
- Keys and buttons are released when the controlling socket closes, when control changes hands, and after eight seconds of silence.

## Layout

- `firmware/src/UsbHid.cpp`: keyboard and mouse reports
- `firmware/src/WebServer.cpp`: pages, API, WebSocket, file updates
- `firmware/src/Updater.cpp`: updates from GitHub releases
- `firmware/include/GithubRoots.h`: the root certificates it trusts
- `firmware/src/WifiManager.cpp`: hotspot, scanning, router connection
- `firmware/src/Storage.cpp`: saved settings
- `firmware/data/`: web UI, one page for every screen
  - `index.html`, `css/app.css`: markup and styles
  - `js/gate.js`: sign-in, connection, keyboard capture
  - `js/app.js`: drawn keyboard, trackpad, network and settings panel
  - `js/mobile.js`: phone and tablet screen (key strip and system keyboard)

## License

Copyright 2026 Aleksander Styrcz. The code is under the [Apache License 2.0](LICENSE): you may use, change, share and sell it under those terms.

The license doesn't cover the project's names and icon. [TRADEMARKS.md](TRADEMARKS.md) says how you may use them.

The libraries keep their own licenses, listed in [NOTICE](NOTICE). Some are under the LGPL, so if you share firmware files or sell boards, include the license texts and let people rebuild the firmware with their own versions of those libraries.
