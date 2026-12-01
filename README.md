# ESP32 UART Bridge for Flipper Zero

A Flipper Zero app for using a computer's serial terminal or Espressif's `esptool`
with an ESP32 connected to the Flipper. The app exposes a second USB serial port
and lets you hold the target's BOOT and EN lines low independently from the keypad.

## Wiring

| Flipper Zero header | ESP board |
| --- | --- |
| 13 (TX) | UART0 RX |
| 14 (RX) | UART0 TX |
| 8, 11, or 18 (GND) | GND |
| 2 (PA7) | BOOT strap, such as GPIO0 on ESP32 or GPIO9 on ESP32-C3 |
| 3 (PA6) | EN / CHIP_PU / RESET |
| 1 (5 V), optional | A board input rated for regulated 5 V |
| 9 (3.3 V), optional | A board or module input rated for regulated 3.3 V |

Use one power source and check the target board's input rating and peak current.
Disconnect the ESP board's own USB cable when powering it from the Flipper. If
using external power, connect the grounds and leave both Flipper power pins
disconnected. UART, BOOT, and EN use 3.3 V signaling. The app releases BOOT and
EN to the target's pull-ups and pulls them low only while the buttons are held.
Use the board's BOOT and EN button nets or provide the pull-ups specified for
your module.

Pin 1 gets power from the Flipper's USB cable. When running on battery, enable
**GPIO → 5V on GPIO** before opening the app if using pin 1. Pin 9 is normally
powered. See [Flipper's GPIO and power documentation](https://docs.flipper.net/zero/gpio-and-modules)
and [Espressif's boot mode documentation](https://docs.espressif.com/projects/esptool/en/latest/esp32/advanced-topics/boot-mode-selection.html).

## Install and use

Download `esp32_uart_bridge.fap` from the repository's GitHub Releases, or
build it below. Copy it to `apps/GPIO/` on the Flipper's microSD card using
qFlipper. Open **Apps → GPIO → ESP32 UART Bridge**. The app starts on USB port 1 (the second serial port); the Flipper
CLI remains on port 0. Open the bridge port on the computer with 8N1, no flow
control, and DTR asserted. DTR and RTS do not drive the target pins.

- Press **Up** for UART settings. Use **Left/Right** to select **Follow USB host**
  or a fixed baud from 9600 through 921600. Host mode starts at 115200 and
  follows supported baud requests; fixed mode ignores the host baud.
- In UART settings, press **OK** to switch between USB port 1 and USB port 0.
  Port 0 temporarily replaces the Flipper CLI. Switching ports reconnects USB,
  so reopen the selected COM port on the computer afterward.
  If USB is locked or in another mode, BOOT and EN still work. Close qFlipper
  or the other USB session, then open UART Settings and press **OK** to retry.
- Press **Down** from the main screen for the wiring pinout. Press **Back** to
  return from settings or pinout. Settings reset when the app is relaunched.

- Hold **Left** to pull BOOT low.
- Tap **OK** to latch BOOT low or release it, so you can enter the bootloader one button at a time.
- Hold **Right** to pull EN low. Release Right to reset the target.
- To enter the ROM bootloader, hold Left, press and release Right, then release Left. With the latch, tap OK, press and release Right, then tap OK again.
- To boot normally, press and release Right while BOOT is released.
- Press **Back** to exit and restore the original USB mode.

After entering the bootloader manually, test communication with esptool v5.
Replace `/dev/ttyACM1` with the bridge's serial port.

```sh
esptool --port /dev/ttyACM1 --baud 115200 --before no-reset --after no-reset flash-id
```

Use the same reset options with your board's normal `write-flash` command and
reset with Right when done. See [esptool's reset options](https://docs.espressif.com/projects/esptool/en/latest/esp32/esptool/advanced-options.html).

## Build from source

Use x86-64 or ARM64 Linux (WSL2 works), GNU Make and tar, system Python 3.11
or newer, and [uv 0.11.19](https://github.com/astral-sh/uv/releases/tag/0.11.19).
On Windows, run the build from the Linux filesystem inside WSL2.

```sh
make
cd dist && sha256sum -c esp32_uart_bridge.fap.sha256
```

The build produces `dist/esp32_uart_bridge.fap` for the Flipper Zero (F7,
firmware SDK 1.4.3, API 87.1) and a SHA-256 checksum alongside it. Downloaded
dependencies and the isolated environment live in the gitignored `.build/`
directory. `make clean` removes `.build/` and `dist/`. uFBT embeds a
debug-file checksum that can vary with the build path, so verify downloads
against the checksum from their own release.

### Dependency updates

- `pyproject.toml` pins uv and uFBT. `uv.lock` records all PyPI build packages
  and their hashes. The build installs locked wheels, and dependency resolution
  applies a seven-day cooldown to new PyPI artifacts.
- `tools/flipper-build.lock` pins the official SDK and both Linux compiler
  archives by version, URL and SHA-256. The compiler archives include the
  embedded Python and SCons that execute the build. Initial checksums were
  taken from the official HTTPS downloads. Review upstream changes and verify
  archive digests before changing these pins.
- Update dependencies in a reviewed PR. Use `uv lock --upgrade` to refresh
  allowed transitive packages or edit the exact uFBT pin first to change uFBT.
  Review lockfile changes, including wheel hashes and upload dates, and run a
  clean build. Review GitHub Action updates and pin each to a full commit SHA.

### Release a build

Push a version tag such as `v0.2.0` for the reviewed commit. After the build
passes, the workflow verifies the checksum and attaches the app and checksum
to a draft GitHub Release for that tag. Review the draft and click **Publish
release** when it is ready. Reruns refresh draft assets and leave published
releases intact. To verify a download on
Windows, compare the SHA-256 in the checksum file with PowerShell's
`Get-FileHash .\esp32_uart_bridge.fap -Algorithm SHA256`.

### Contributing

Open a pull request for changes to `main`. Resolve review conversations and
update the branch with the latest `main` before merging. GitHub requires the
**PR lint / trusted main** status from GitHub Actions.

The lint workflow runs from the base branch. It checks whitespace and parses
changed Python, Flipper manifests, TOML, and lockfiles as data. Build and release
automation runs on merged `main` commits and version tags. Run `make` locally
to check compilation before opening a PR.
