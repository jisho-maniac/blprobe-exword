# BLProbe — EX-word backlight dimming / lid switch investigation

[日本語版 README](README.ja.md)

BLProbe is a small homebrew probe app for CASIO EX-word DATAPLUS 5/6/7
(add-on content format), written to investigate why homebrew apps dim
to minimum brightness after about 30 seconds, and whether the lid
switch can be read from an app. All findings below were verified on
real hardware: an **XD-A4800 (DATAPLUS 5)**, in December 2026.

> **Unofficial homebrew.** This project is not affiliated with or
> endorsed by CASIO. Use at your own risk. Writing to interrupt
> controller registers can hang the device; a power cycle restores
> the stock configuration.

## Findings (XD-A4800, verified on device)

### The 30-second dimming

- While a homebrew app runs, after ~30 s without the stock OS seeing
  activity, the screen dims to minimum brightness (1/5) and does not
  recover on key presses or redraws inside the app. Exiting and
  relaunching restores brightness.
- The stock settings have a brightness level (1/5–5/5; the test unit
  was at 3/5) and auto-power-off (3/6/10/15/30/44/60/90 minutes),
  but **no "backlight on-time" setting** on the XD-A4800, so the
  30 s dimming cannot be configured away.
- Masking all interrupts (`SR.IMASK=0xF`) in the main loop stops the
  dimming, but also stops lid-close screen-off and auto-power-off.

### Which interrupt dims the screen?

Binary search over `SR.IMASK` (IMASK=L masks priorities ≤ L):

| IMASK level | Result after 40 s |
|---|---|
| 7 | dimmed |
| 11 | not dimmed |
| 9 | not dimmed |
| 8 | not dimmed |

So the dimming interrupt has **priority 8**. Reading the SH7724
INTC priority registers (INTPRI00, IPRA–IPRL) showed exactly **one**
source at priority 8: **RTC** (`IPRK=0x8D00`).

Other values read on the test unit:

- `INTPRI00=0xDD500000` (IRQ0=D, IRQ1=D, IRQ2=5, rest 0)
- `IPRB=0xC000` (LCDC=C), `IPRF=0xD000` (KEYSC=D), other IPRs 0
- boot `SR=0x40000000` (IMASK=0)
- syscall entry pointer `*(0x74000000)=0x803073CC`
- interrupt handler table: code `0x400 -> 0x80043E18`,
  126/126 codes (0x40–0xFE0 step 0x20) nonzero
- `ICR0=0x80C0`, `ICR1=0xAB00`, `INTREQ00=0x00`, `INTMSK00=0x10`,
  `NMIFCR=0x8000`, `USERIMSK=0x00000000`
- `IMR0..12 = 07 0F 07 FC 70 77 1B FF 07 12 15 01 38`

### Stopping only the dimming: mask RTC PRI

The RTC periodic interrupt (PRI) is **IMR10 bit1**
(`IMR10=0xA40800A8`, `IMCR10=0xA40800E8`; SH7724 manual §13.3.8/13.3.9,
Table 13.5). On the test unit `IMR10=0x15`, i.e. ATI and CUI already
masked, only PRI enabled.

- Write `0x02` to IMR10 → PRI masked (only bits written as 1 are
  affected). With `IMASK=0` (all other interrupts enabled), the
  screen **did not dim** after 40 s.
- Write `0x02` to IMCR10 → PRI unmasked. Read-back confirmed
  restore (`IMR10 0x15 -> 0x17 -> 0x15`, "restored OK").
- The RTC time counter keeps running while PRI is masked, so
  reading the clock registers is unaffected. One pending periodic
  interrupt may be delivered right after unmasking.
- Caveat: lid-close screen-off and auto-power-off appear to be
  handled in the RTC periodic processing, so they **do not work**
  while PRI is masked (verified for the lid: closing it during the
  mask test did not turn the screen off).

This replaced the IMASK=0xF approach in our memo app: mask PRI at
startup, unmask on exit, leave IMASK at its boot value. File
syscalls then need no interrupt toggling.

### Lid switch

A GPIO/IRQ diff test (baseline with lid open, then watch while
closing/opening the lid) found exactly two changed bits:

- `PSDR (0xA405013E) bit4` — pin **PTS4**, configured as a general
  port input. Open = 1, closed = 0 (inferred from
  `base=0x10 diff=0x10 now=0x10`; final polarity confirmation is
  still pending, see below).
- `INTREQ00 bit5` — **IRQ2** request (priority 5, low-level detect).

So an app can poll PTS4 to detect lid close. Our memo app uses
this to save and exit when the lid closes (implemented; on-device
confirmation pending at the time of writing).

### Not achieved / not confirmed

- **Direct backlight brightness control was not found.** Register
  diffs (PFC/GPIO, TPU, CPG, LCDC) between bright and dim states
  showed no change, and I2C monitoring at the dimming moment showed
  no traffic. The backlight is presumably driven by a power
  management IC outside these registers.
- Other models (XD-N4700 / DATAPLUS 7, DATAPLUS 6) are untested:
  register values, PTS4 assignment and even homebrew support may
  differ.
- Lid polarity (open=1/closed=0) is inferred from one diff run;
  treat it as provisional until confirmed by a live readout.

## BLProbe screens

INFO screen shows boot SR and test state. Keys:

- **Left/Right + ENTER**: IMASK level test — set `SR.IMASK` to the
  chosen level for 40 s (RTC countdown); report whether it dimmed.
  If it dimmed, exit and relaunch before the next level.
- **F1**: read syscall entry pointer `*(0x74000000)`.
- **F2**: read interrupt handler table (1st press: code 0x400 only;
  2nd press: scan 0x40–0xFE0 step 0x20).
- **F3**: handler list (after F2 scan).
- **F4**: INTC dump — 1st press priority registers with priority-8
  sources highlighted; 2nd press mask/control registers.
- **F5**: RTC PRI mask test — masks IMR10 bit1, runs 40 s at
  IMASK=0 (close the lid during it to test lid-off), then restores
  via IMCR10 and shows read-back values.
- **F6**: lid switch diff test — 3 s baseline with lid open, then
  up to 60 s watching GPIO/IRQ registers while you close/open the
  lid; lists changed bits.
- **BACK/POWER**: exit (SR restored; F5 mask always restored).

Each risky read is preceded by a marker screen, so if the app drops
back to the dictionary screen you can tell which read caused it.
The app writes nothing to files. The only register writes are the
IMR10/IMCR10 `0x02` writes in the F5 test.

Register addresses and bit layouts were confirmed against the
SH7724 User's Manual: Hardware Rev.1.00 (§13 INTC, §48 PFC);
see [docs/INTC_NOTES.md](docs/INTC_NOTES.md) (Japanese).

## Building

Requires [devkitSH4](https://brain.fandom.com/ja/wiki/devkitSH4)
(which installs libdataplus). Then:

```sh
export DEVKITSH4=<path to sdk>
make            # builds build/ja/BLPRB/
make install    # copies to ~/.local/share/exword/
```

Build notes:

- `-O1 -fno-ivopts`: gcc 8.3 for SH miscompiled a loop at -O2/-O3
  in a sibling project.
- **No `--gc-sections` / `-ffunction-sections`**: the first BLProbe
  build with them crashed on the XD-A4800 before showing any screen
  (returned to the dictionary screen). Removing them fixed it.
  The exact cause is unconfirmed.

## Installing on the device

Use [libexword](https://brain.fandom.com/ja/wiki/Libexword):
put the EX-word in Library → Communication standby, then in the
libexword shell `connect`, `dict auth <your-user>`,
`dict install BLPRB`. To update, `dict remove BLPRB` first.
APPID is `BLPRB`, title `BLProbe`.

## License

GPL-2.0 (see `LICENSE`), because this project is based on the
GPL-2.0 exword-template / Gnuboy EX libc subset. The embedded font
glyphs are derived from Noto Sans CJK JP under SIL OFL 1.1
(see `OFL.txt` and `NOTICE.md`).
