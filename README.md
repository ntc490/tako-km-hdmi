# Tako (蛸)

*Octopus*: one keyboard, many arms. Tako is a hardware keyboard-and-mouse switch
built from Raspberry Pi Picos. A central **reader** Pico hosts your real
keyboard and trackball, and one **emulator** Pico per computer presents a
keyboard and mouse that stay enumerated all the time.

- **Instant switching.** A hotkey re-points the input stream; no computer sees a
  USB unplug, so there's no multi-second re-enumeration. Works at login screens
  and in firmware setup.
- **Keeps your machines awake while you work,** with any keyboard, and lets
  them sleep and lock on their own timers when you step away.
- **Drives an HDMI matrix** over RS-232, so one hotkey can switch the keyboard,
  mouse and video together (in progress).
- **Sumi** (in planning): a small tray app on each computer that talks to Tako
  over a vendor HID interface, for status, mode control and a shared clipboard.

## Layout

| Path | What |
|---|---|
| [docs/](docs/README.md) | Design: architecture, power, wiring, [pinout](docs/pinout.md), bus protocol, HDMI matrix |
| [firmware/](firmware/README.md) | RP2040 firmware (Pico SDK + TinyUSB + Pico-PIO-USB): `reader`, `emulator`, bench-test tools |
| [sumi/](sumi/PLAN.md) | The Sumi host app: plan, udev rule, HID loopback test |
| `matrix_query.py`, `edid_timing.py`, `swap_test.py` | Scripts for exploring the HDMI matrix over a USB-serial adapter |

## Status

A working prototype on the bench: the reader with keyboard and trackball, three
emulators, keyboard/mouse switching, keep-awake sessions. The HDMI matrix port
and the emulator-to-reader return lines are wired and tested with bench
firmware; the production firmware doesn't use them yet.

## Building

See [firmware/README.md](firmware/README.md). In short, with `PICO_SDK_PATH` set:

```
cd firmware && cmake -B build -DPICO_BOARD=pico && cmake --build build -j
```

Then hold BOOTSEL on each Pico, plug it in, and copy `reader.uf2` or
`emulator.uf2` onto it. Later updates don't need the button: Sumi's
**Firmware ▾** menu reboots any Pico into its bootloader.

## License

Tako is free and open: use it, build it, change it, share it. If you distribute
something built from it, including a product, share your changes under the same
terms.

| What | License |
|---|---|
| Firmware, Sumi, scripts (all code) | [GPL-3.0-or-later](LICENSE) |
| Hardware designs (schematics, PCB, enclosure, as they appear) | [CERN-OHL-S-2.0](LICENSES/CERN-OHL-S-2.0.txt) |
| Documentation (`*.md`) | [CC BY-SA 4.0](LICENSES/CC-BY-SA-4.0.txt) |
| `firmware/qmk/tako_keymap_snippet.c` | [GPL-2.0-or-later](LICENSES/GPL-2.0-or-later.txt), to match QMK |
| `firmware/pico_sdk_import.cmake` | BSD-3-Clause (copied from the Pico SDK) |

Each source file carries an SPDX header. Contributions are accepted under the
same license as the files they change.

For other licensing arrangements, open an issue.
