# HDMI Matrix — RS-232 Reference

The video half of the system. Kodō's reader drives this over RS-232 so one hotkey
switches keyboard/mouse *and* video together.

## The device

- Reports banner **`MX0402_N210_B60 V1.0.2`** on power-up.
- It is the OEM twin of the **Binary B-660-MTRX-4X2** (4K HDR HDMI matrix,
  4 inputs × 2 outputs). Use that unit's *API Command Set v1.0.0* as the protocol
  reference.

## Serial parameters

| Param | Value |
|---|---|
| Baud | 115200 |
| Data / Parity / Stop | 8 / None / 1 |
| Flow control | **None** |
| Framing | `[Command] [Parameter(s)]<CR><LF>` |
| Case | **Case-sensitive** |

## Wiring / levels

3-pin **Phoenix** connector, **crossover**, matrix pins labeled from the matrix's
own perspective:

| Your side | → | Matrix pin |
|---|---|---|
| TX | → | **RX** |
| RX | → | **TX** |
| GND | → | **G** |

The matrix port is **true RS-232 levels**, so the Pico's 3.3 V TTL UART needs a
**MAX3232** level shifter (Pico UART0 GP12/GP13 ↔ MAX3232 ↔ matrix). Trap: your
TX must land on the pin labeled **RX** — swapping there gives you the banner
(receive works) but no command response (transmit never reaches the matrix).

## Command reference (verified subset)

All commands case-sensitive, `<CR><LF>` terminated.

| Function | Command | Returns |
|---|---|---|
| Route input→output | `SET SW in<i> out<o>` | `SW in<i> out<o>` |
| Route input→all outputs | `SET SW in<i> all` | `SW in<i> all` |
| Get one output's source | `GET MP out<o>` | `MP in<i> out<o>` |
| Get all mappings | `GET MP all` | `MP in1 out1` / `MP in2 out2` … |
| Set input EDID | `SET EDID in<i> <prm>` | `EDID in<i> <prm>` |
| Get all input EDID | `GET EDID all` | `EDID in<i> <prm>` … |
| CEC power on/off | `SET CEC_PWR out<o> <on\|off>` | `CEC_PWR …` |
| Auto-CEC power fn | `SET AUTOCEC_FN out<o> <on\|off>` | `AUTOCEC_FN …` |
| Firmware version | `GET VER` | `VER <x>` |
| Factory reset | `RESET` | `RESET` |

- `in` = `in1..in4`, `out` = `out1,out2`.
- **EDID presets** (`prm`): 1 = Restore Defaults (pass-through, the *slow* default);
  2/3 = copy from out1/out2; 4–6 = 4K@60 4:4:4 HDR (2.0/5.1/7.1ch); 7–8 = 4K@30;
  9–11 = 1080p. **Note the 18 Gbps bandwidth trap below.**

Example switch: `SET SW in1 out2<CR><LF>` → routes input 1 to output 2.

## Known limitations (affect firmware expectations)

- **Not a seamless switcher.** Every route change re-establishes the HDMI link
  (HPD pulse + HDCP 2.2 re-auth) → the *display* re-syncs (~1–2 s) and the
  *source* briefly sees a disconnect. No command removes this; there is no
  HPD-hold / seamless feature. Set user expectations accordingly.
- **Output scaling is automatic** (4K or 1080p per output) — no front-panel,
  IR, or RS-232 control. You cannot force output resolution.
- **Bandwidth:** 4K@60 4:4:4 (18 Gbps) needs HDMI cables ≤5 m; ≤10 m → 4K@30 or
  4K@60 4:2:0; longer → 1080p. Forcing EDID preset 4 on a long cable causes a
  fallback to 1080p. Recommended default is **preset 1 (pass-through)** unless
  cables are short and displays match.
- Turn off `AUTOCEC_FN` on both outputs to avoid display power-cycle delay on
  switch.

## Reference implementation

`../matrix_query.py` (pyserial) exercises this protocol: query, interactive,
listen, loopback self-test, monitor (wiggle-test), stateless `--toggle`, and
`--fix-edid`. Kodō's reader replicates the `SET SW` portion in firmware over the
MAX3232.

Source PDF: *API_Command_Set_B-660-MTRX-4X2_v1.0.0* (snapav.com).
