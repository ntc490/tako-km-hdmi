# Plan: one-package firmware updates from Sumi (WIP)

> **WIP: not ready to build.** Drafted 2026-12-18 so the design isn't lost.
> Most decisions are made (see [Decided](#decided)); a few are still
> [open](#open-questions). This would be the "firmware update" feature of the
> [standalone device protocol](plan-device-protocol.md).

## Why

Today, flashing means sending each Pico to its bootloader from Sumi's
**Firmware ▾** menu, then copying a `.uf2` file onto its drive. For the
reader, that also means swapping its power cable for a computer. It works,
but it's five separate flashes, and the reader's is awkward.

Goal: **one package, one action.** From Sumi or a command line, the user
picks `tako-<version>.pkg`, and the reader and every emulator end up on that
version. No cables move, nothing is opened, and a failed update leaves every
Pico working.

## How it flows

```
Sumi ──USB──► emulator (this computer) ──return line──► reader ──bus──► every emulator
      package upload                                  stage in flash   one broadcast
```

1. **Upload.** Sumi sends the package to the reader through this computer's
   emulator, the same path a clipboard upload takes. The reader checks each
   chunk and writes it to a staging area in its flash: the package (about
   150 KB) doesn't fit in the reader's RAM next to the clipboard slot.
2. **Verify.** The reader checks the whole package: format, checksums, that
   the images are for this hardware, and version rules (below).
3. **Emulators.** The reader broadcasts the emulator image over the bus once;
   every emulator receives it at the same time. Each one stages it in its own
   flash and reports back on its return line which chunks it is missing. The
   reader resends only those, addressed to the emulator that needs them.
   When an emulator has the whole image and its checksum matches, the reader
   tells it to install, and it reboots into the loader (below).
4. **Wait for the emulators.** Each emulator comes back up and reports its
   new version in its status. An emulator that doesn't (unplugged, powered
   off) is reported, not fatal: it can be updated later (see
   [open question 1](#open-questions)).
5. **The reader goes last.** It reboots into its loader, which installs the
   staged reader image. The reader comes back up on the new version and Sumi
   reconnects.

Keyboard and mouse input pauses for the duration. Sumi shows progress per
Pico and the outcome.

**Rough timing.** The upload is the slow part: at today's clipboard-upload
rate (56 bytes every 2 ms, about 28 KB/s), 150 KB takes 5–6 s. The bus
broadcast of the emulator image (about 40 KB at 1 Mbps) takes under a second.
Installing and rebooting adds a few seconds per Pico.

## The loader

A running RP2040 program can't safely overwrite itself, and the chip has no
built-in way to update while running. So each Pico gets a small loader at the
start of flash, the standard RP2040 pattern (e.g.
[pico-flashloader](https://github.com/rhulme/pico-flashloader); start from
something like it rather than from scratch):

- **The loader is never updated in the field.** It's small and simple, and is
  flashed once with BOOTSEL. Updating it would need BOOTSEL again.
- **Install:** on boot, if a verified image is waiting in staging, the loader
  copies it into the app area, checks the copy (CRC-32), then starts it.
- **Power loss mid-copy:** the "waiting" flag is cleared only after a verified
  copy, so the loader just copies again on the next boot.
- **No rollback copy.** A firmware that installs fine but crashes or
  misbehaves is fixed by hand: BOOTSEL and a `.uf2`, as today. Nothing can
  brick a Pico for good, and the flash a backup would take stays free.

### Flash layout (2 MB Pico, a starting point)

| Region | Size | Holds |
|---|---|---|
| boot2 + loader | 16 KB | the SDK's flash boot stage and the loader |
| app | 512 KB | the running firmware (reader: 117 KB today, emulator: 40 KB) |
| staging | 512 KB | the incoming image (the reader: the whole package) |
| state | 4 KB | the loader's flags: image waiting |
| free | ~940 KB | future: a pedometer history that survives reboots |
| settings | 64 KB, at the end | Tako's config ([plan](plan-device-config.md)); updates never touch it |

Both firmwares get a linker script that starts the app after the loader. The
same layout on the reader and the emulators keeps one loader for both.

## The package

One file with both images and enough metadata to refuse a bad one:

- **Header:** a magic number, the package format version, the Tako version,
  and the minimum version it can be installed over (see below).
- **Per image:** which Pico it's for (reader or emulator), its version, size,
  and CRC-32.
- **Images:** the raw binaries.

A small custom container, made by a script in `firmware/tools/`: simple to
parse on the reader. CRC-32 catches a corrupted transfer, which is all that's
needed; no signing.

## Gotchas

- **The update messages must be right the first time.** They're handled by
  the firmware that's already running, so a mistake in version 1 can only be
  fixed by... an update over version 1. Keep them small, versioned, with room
  to grow (a "capabilities" answer before anything is sent).
- **Flash writes stall the chip briefly.** Erasing and writing flash pauses
  everything that runs from flash, on both cores. On the reader, core 1 runs
  the USB host, so the update pauses USB input (simplest) rather than trying
  to keep it running.
- **Mixed versions during an update.** For a while the emulators run the new
  version and the reader the old. Either the bus protocol stays backward
  compatible across one version, or the package says which order is safe.
  The "minimum version to install over" field catches the cases that aren't.
- **An emulator that's unplugged or off** misses the broadcast; see
  [open question 1](#open-questions).
- **The first install is still by hand.** Every Pico needs the loader and a
  loader-aware app flashed once with BOOTSEL. After that, everything goes
  through packages.
- **RP2350 (Pico 2) has this built in** (A/B partitions in its boot ROM), so
  most of the loader work would disappear there. Decided against for now:
  Tako stays on the RP2040 and gets the loader. See
  [plan-device-config.md](plan-device-config.md#a-pico-2-reader-would-make-this-easier).

## User interface

- **Sumi:** **Firmware ▾ → Update Tako…** picks a package, shows what it will
  install (current and new version per Pico), asks once, then shows progress
  per Pico and the result. The existing per-Pico "bootloader" items stay, for
  manual flashing.
- **Command line:** `sumi update tako-1.3.0.pkg` ([plan](plan-sumi-cli.md)),
  with the same steps and output, for scripting and SSH.
- **The reader's piezo** marks the start, each emulator finishing, and the
  end, so an update in progress is audible.

## What gets built

1. **The loader**, shared by the reader and the emulators, plus the linker
   changes in each app.
2. **The package builder** script, run by the firmware build.
3. **Update messages:** Sumi → reader (upload, verify, start, progress) and
   reader → emulators on the bus (image chunks, missing-chunk reports,
   install).
4. **Sumi and the CLI.**
5. **Tests:** a host-side simulation of the bus transfer (lost chunks, an
   emulator that drops out), and bench tests that pull power mid-copy on a
   real Pico.

## Decided

- **The RP2040 gets a loader;** no move to the RP2350 yet.
- **Package format:** a custom container, not a multi-image UF2.
- **CRC-32 only;** no SHA-256, no signing.
- **No rollback copy:** BOOTSEL is the last resort.
- **One path for everything:** every Pico is updated through the reader, even
  the emulator on the computer doing the update. One path to build and test.
- **QMK devices (the Kubocho):** later, if ever.

## Open questions

1. **Catching up an emulator that missed the update.** Say emulator 3's
   computer is off during an update: the other Picos move to 1.3, emulator 3
   stays on 1.2. When it comes back, how does it get 1.3?
   - **Automatically:** the reader still has the package in its staging area,
     notices emulator 3 reporting 1.2, and sends it the image over the bus on
     its own. Costs nothing extra in flash.
   - **On request:** Sumi shows "emulator 3 is out of date", and you run the
     update again.

   Suggestion: automatic, with Sumi showing it happening.
