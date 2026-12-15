# Gift Radar release notes

## gift-1.0 (December 2026)

The first version: a Christmas present, forked from Plane Radar 1.0
(`../plane-radar/projects/radar`, branch `esp32projects` at cd09efe).

**New**
- **Three windows, two big buttons:** the buttons name the other two windows
  (Weather, Planes, Where's Gary?), changing as she moves. The screen stays
  on the chosen window; every start opens on Weather.
- **Weather:** analogue clock (with second hand), day and date, Solihull's
  weather in plain words and a 3-day outlook. Source: Open-Meteo, Met Office
  model, every 30 minutes (`forecast.c`, `forecast_parse.c`).
- **Where's Gary?:** follows N40CQ (ADS-B) and N177RF (ADS-B and OGN). Shows
  the live track, or the last flight saved in NVS, on a map built from
  Natural Earth (`gary.c`, `gary_track.c`, `ui_gary.c`, `tools/make_map.py`),
  with towns, state codes and + / - zoom.
- **"Gary is flying!" popup:** Yes, show me / Not now (asks again in an hour).
- **Night clock:** 22:00 to 07:00, a big dimmed analogue clock; a tap wakes the
  windows for 5 minutes.
- **Wi-Fi from a phone without losing the old one:** the setup button appears
  only after 10 minutes offline and needs a 3-second hold; setup gives up
  after 15 minutes and goes back to the saved Wi-Fi.
- **Settings page** at `http://mumsradar.local/`, with a "Pretend Gary is
  flying" button for testing.

**Kept from 1.0:** watchdogs and restarts, updates over Wi-Fi with rollback,
`/health`, crash notes, the radar drawing, runways and the runway in use.

**Dropped:** gliders from OGN on the radar, Movements, the airport picker,
the Debug panel, the mirror, routes and airline lookups, METAR/AWOS panels.

**Technical**
- Project `gift_radar`, `PROJECT_VER gift-1.0`. OTA accepts only Gift Radar
  builds. Same partition table (two 4 MB slots).
- Settings and flights in NVS namespace `gift`; the Wi-Fi stays in `radar`.
- Builds with 0 warnings on ESP-IDF v5.5.2: `gift_radar.bin` 2.24 MB.

### Since the first draft (15 Dec): trimmed, and a better map for Gary

**Where's Gary? map**
- **Gary always in the middle of the map**, far enough out for the whole
  flight round him.
- **+ and - buttons** on the map's right edge: in (8 times closer), out to
  the whole Northeast (16 times further). Back to the whole flight when the
  window opens, and after 2 minutes without a touch.
- **Speed:** "3,200 feet up at 70 mph. Flying for 25 minutes." (ground
  speed, to the nearest 5 mph).
- **Towns and cities** (Natural Earth, 20,000 people or more): fewer as it
  zooms out; cities over 500,000 in larger type.
- **States:** faint two-letter codes (NY, VT) under the lines, and the words
  say where: "In the Pipistrel N40CQ over New York, near ...", "From
  Saratoga County Airport, New York, and back again."
- **The small world map is gone.**
- Names no longer cover Gary's dot, the scale bar or the buttons.
- N40CQ is "the Pipistrel" on screen ("Up in the Pipistrel N40CQ").
- **N177RF's OGN trackers are found by registration** in the Devices
  Database once a day (`?registration=N177RF`), not a fixed list: up to 8,
  so an added or swapped tracker is followed without a new build. Saved in
  NVS (`ogn`); `/health` shows "connected, 4 of 4 trackers".

**Trimmed**
- Map data: North America only, no world outline: 377 KB to 163 KB.
- Airport table: Britain, the US and Canada only (2,187 airports, from 18,000).
- Gone: the AWOS feed and METAR text reader (5B2 only, never used for EGBB),
  TAF, visibility, cloud and pressure parsing; the radar's selection halo
  (nothing can be selected); the glider colour bands (no OGN traffic on
  the radar); demo traffic, airport presets and other unused helpers.
- Firmware: 2.98 MB to 2.24 MB.
