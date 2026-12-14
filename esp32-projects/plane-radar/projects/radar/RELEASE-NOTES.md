# Plane Radar release notes

## 1.0 (December 2026)

The finished radar. Nothing new on the screen; the code is reorganised for the
long run and the forks to come.

- **main.c split by part.** main.c is now just the start (390 lines, from 3,693).
  The screen is in eleven `ui_*.c` files sharing `ui.h`, one per part.
  - The code was moved line for line: a script checked that every line of the
    old main.c is in the new files.
  - The only differences: `static` came off what other files use, and the
    forward declarations went into `ui.h`.
  - It builds with 0 warnings. Internal RAM is unchanged (+40 bytes).
- **The board's health at `/health`** (vitals.c, health.html):
  - uptime, starts and the last restart's reason;
  - internal RAM and PSRAM, now and at their lowest, and the largest free block;
  - Wi-Fi signal and drops;
  - when each data source last delivered;
  - one sample an hour for 48 hours, with a chart and a verdict ("steady", or
    "the lowest has fallen N KB since hour 1").
  - JSON at `/health.json`, updated every 10 s.
  - Linked from the settings page. The serial monitor logs one line an hour.
- **A name for the router.** The radar now tells the router it is
  `planeradar` (DHCP), as it already told phones (`planeradar.local`). It
  shows in the router's device list by name, ready for a fixed address.
  `RADAR_HOSTNAME` in main.c changes both.
- **README rewritten** as an owner's guide: the screen, setup, the pages, the
  data sources and their terms, updating, where things are in the code, how
  to make a smaller radar from this one, and how to run a long test.
- The web server takes up to 12 pages, up from 8 (8 in use).

## Before 1.0

Versions 03 to 25.2 follow the lessons, one ticket each. See
`../../README.md` for the list and each lesson for the detail. The last of
them:

- **25.1, 25.2:** 5B2's own AWOS every minute, read by our own METAR reader;
  on the mirror too.
- **24.1, 24.2:** the runway in use, worked out from the traffic.
- **23.1, 23.2:** the weather: METAR, TAF, wind on each runway, the arrow.
