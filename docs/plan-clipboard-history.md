# Plan: clipboard history in Sumi (WIP)

> **WIP: not ready to build.** Drafted 2026-12-15 so the idea isn't lost. The
> decisions in [Open questions](#open-questions) need settling first, and the
> design may change before anything is implemented.

## Why

On the Mac, Jumpcut keeps a history of copied text, and a hotkey cycles back
through it and pastes the one you stop on. Folding that into Sumi would give
one clipboard tool on every computer at the desk (Linux and macOS alike) and
one app fewer to install. Sumi already moves clips between computers with
Hyper+C / Hyper+V; what's missing is a deeper history and a hotkey or two to
walk it.

## The idea in one paragraph

Sumi watches the computer's own clipboard and keeps the last N text copies,
plus the shared Hyper+C clips. Holding Hyper and pressing a key (Hyper+B, say)
opens a small window showing the previous clip; more presses step back,
Shift steps forward, Esc cancels, and letting go of Hyper pastes the clip
shown. Hyper+V keeps working exactly as today. The Sumi window gains a short
"Recent" list for picking a clip with the mouse.

## Hotkeys go through Tako, not the OS

The reader already catches Hyper+C / Hyper+V before the computer sees them, and
it would catch the history keys the same way, then tell that computer's Sumi
what to do. That means:

- The same keys work on every computer, with no global-hotkey API.
  This matters on Niri, where an app can't grab a global hotkey at all.
- No macOS Accessibility permission, which a work laptop may not allow.
- **But only on Tako's keyboard.** On the MacBook's built-in keyboard away
  from the desk, the keys do nothing; Jumpcut would still work there. A
  Mac-only fallback hotkey in Sumi could come later if that matters.

### Sketch of the key handling (reader)

Hyper+V stays an instant paste of the current clip. Cycling goes on a key of
its own, so it never slows down a plain paste:

| Keys (Hyper held) | Effect |
|---|---|
| B | open the history at the previous clip; each further B goes one older |
| Shift+B | one newer |
| Esc | close, paste nothing |
| release Hyper | paste the clip shown |

This builds on the existing `HK_CLIP` state, which already follows repeated
keys while Hyper stays held.

### Sketch of the protocol

These are new messages from the reader to the app. The protocol version goes
up by one, and the emulators just relay the new messages unchanged.

- **Step** `[direction]`: show the next older or newer clip.
- **Pick:** Hyper was released, so put the clip shown on the clipboard and paste it.
- **Cancel:** close the window.

A Pick works like a paste today: Sumi sets its own clipboard and sends
`INJECT` for the paste chord, inside the reader's existing 5 s window. The names
need care: `HISTORY` / `GET_HISTORY` already belong to the pedometer.

## What Sumi keeps

- **What it captures:** text copies made on this computer, whether with
  Cmd+C, Ctrl+C or Hyper+C (`QClipboard.dataChanged`). Text only at first:
  images and files are out of scope.
- **Size:** the last 50 entries (configurable). A copy of an entry already in
  the list moves that entry to the top rather than adding a duplicate.
- **Secrets:** skip clips that password managers mark as concealed or transient:
  `org.nspasteboard.ConcealedType` / `TransientType` on macOS (1Password and
  others), and `x-kde-passwordManagerHint` on Linux (KeePassXC). Add a
  "Clear history" button too.
- **Shared clips:** Hyper+C clips from the other computers appear in the
  history as well (see the open questions for how they get there).

## UI

- **The cycling window:** small, centered, no title bar, a few lines of
  the clip with its position ("3 of 50"). It closes on Pick or Cancel. It needs
  the same Niri window rule as the main Sumi window (float, no focus steal).
  Taking focus would also break the paste, since the paste chord must land in
  the app you were in.
- **The Sumi window:** a "Recent" section with the last 5–10 entries, one line
  each. Clicking one puts it on the clipboard (no auto-paste, because the
  window has focus at that point).

## Open questions

1. **The hotkey.** Hyper+B (next to V) is the suggestion. Alternatives:
   Hyper+Shift+V, or reusing repeated V presses (which would change today's
   "repeat V = paste again" behavior).
2. **The work MacBook.** Should copies made on it be captured, or should its
   history only show shared clips? Either way, its local copies never leave
   it. A config switch (`[clipboard] history = false`) could turn capture off
   per computer.
3. **Memory or disk.** Jumpcut keeps history across restarts. Suggestion:
   memory only to start, so nothing sensitive sits on disk; add an opt-in save
   later if it's missed.
4. **How shared clips get into every history.** The reader holds one slot,
   and each Hyper+C replaces it. To have other computers' clips in the
   history, each Sumi would download every new slot as it's announced (up to
   64 KB compressed, over a slow link), or only the slot's preview, with older
   shared clips dropping out of reach. Which one, and is a size cap needed?
5. **Where the cycling window goes.** Screen center, near the mouse, or near
   the text cursor (hard to find across platforms)? And which screen, with
   three displays?
6. **Linux paste target.** Today the paste chord is chosen from the focused
   app via `niri msg`. That should still work, but it's worth checking that
   the cycling window never takes focus.
7. **Jumpcut extras worth copying?** Its bezel shows numbered entries, and you
   can type a digit to jump to one. Is that worth having, or is cycling
   enough?
8. **Pinned clips:** a few entries that never drop out of the history
   (snippets)? Probably later, if ever.

## Cost

- **Reader:** the new hotkey handling and three messages, so one reader flash.
  The emulators don't change.
- **Sumi:** a clipboard watcher and history store, the cycling window, the
  "Recent" list, the concealed-clip filters per platform, and a protocol bump.
- **Tests:** extend `sumi/tests/test_flow.py` (fake reader sends Step / Pick /
  Cancel), and a reader-side check of the key sequence if the hotkey state
  machine changes much.
