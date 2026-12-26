# Mom's Radar release notes

## moms-1.0 (December 2026)

The first version: a Christmas present, forked from Plane Radar 1.0
(`../plane-radar/projects/radar`, branch `esp32projects` at cd09efe).

**New**
- **Three windows, two big buttons:** the buttons name the other two windows
  (Weather, Planes, Where's Gary?), changing as she moves. The screen stays
  on the chosen window; every start opens on Weather. The Where's Gary?
  button reads "Gary's in the air" while he flies, otherwise "Gary flew
  today" or "Gary isn't flying today" (her day, UK time).
- **Weather:** analogue clock (with a sweeping second hand); a half-second
  hold opens the big clock over the whole screen (the night clock, not
  dimmed by day; a half-second hold on it comes back; New York's time on
  two lines at the bottom, as big as the date; a moon top right starts the
  night dimming early and a sun ends it early, until the next timed switch);
  day and date
  ("Tuesday 15" over "December", left-aligned), Solihull's
  weather in plain words and a 3-day outlook. Source: Open-Meteo, Met Office
  model, every 30 minutes (`forecast.c`, `forecast_parse.c`).
- **Planes:** only aircraft within range (no red dots on the ring), each
  with its airline (128 airline codes) or, for a light aircraft calling by
  its registration, the maker ("Piper"); under it, smaller, the height in
  thousands of feet (nearest 500 ft below 10,000, then 1,000: "1.5k",
  "32k") and a solid triangle for climbing, descending or level
  (`font_height_16.c`), taking turns every 2.5 s with the speed over the
  ground in mph, to the nearest 5 ("345 mph"), and the type by the name
  people know ("A380", "737 MAX 8", "PA-28"; 150 ICAO codes, else the code). No airport code
  or runway-in-use marker (the runway is still worked out, for the log).
  A **Zoom** button at the bottom of the side, in line with its words, steps through
  15, 25 and 50 nm, saved like the settings page's range.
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
`/health`, crash notes, the radar drawing and runways.

**Dropped:** gliders from OGN on the radar, Movements, the airport picker,
the Debug panel, the mirror, routes and airline lookups, METAR/AWOS panels.

**Technical**
- Project `moms_radar`, `PROJECT_VER moms-1.0`. OTA accepts only Mom's Radar
  builds. Same partition table (two 4 MB slots).
- Settings and flights in NVS namespace `gift`; the Wi-Fi stays in `radar`.
- Builds with 0 warnings on ESP-IDF v5.5.2: `moms_radar.bin` 2.24 MB.

### Since the first draft (15 Dec): trimmed, and a better map for Gary

- **Renamed Mom's Radar** (it was Gift Radar): the settings page, the
  health page, the network name shown to phones and Macs, the project
  (`moms_radar`, so the file is `build\moms_radar.bin`), the version
  (`moms-1.0`) and the web user agent. Kept as they were: the folder
  (`esp32-projects/gift-radar`), the branch, the hostname `mumsradar` and
  the saved settings (NVS namespace `gift`), so nothing saved is lost. A
  board running a `gift_radar` build refuses `moms_radar` over the air:
  flash it by USB once.

**Where's Gary? map**
- **Gary always in the middle of the map**, far enough out for the whole
  flight round him. Before any flight: centred on Albany International.
- **Gary's aeroplane moves smoothly:** it's drawn on the newest position
  heard (OGN can send one every few seconds), not the last stored track
  point (one every 20 s), with the track joined to it; and between
  positions it glides along its reported track at its speed, for up to
  20 s (dead reckoning), four times a second. It's a small object over
  the map, so gliding never redraws the map. adsb.fi is asked for N40CQ
  and N177RF every 10 s while either is flying (or a test is on), every
  30 s otherwise (`gary_poll_fast`).
- **Smoother coasts and lakes:** the map is built from Natural Earth's
  1:10m data, not 1:50m. Lines are thinned to about 200 m over the
  lower 48 (lat 24-50, lon -125 to -66) and 2 km elsewhere, and stored to
  0.0001 degree (about 11 m), not 0.01 degree (about 1 km), so coasts,
  rivers and lakes follow their real curves close up. Smaller lakes are
  kept in the lower 48. `map_data.c` grows from 163 KB to about 1 MB; the
  firmware is 3.1 MB of the 4 MB slot (26% free). The land fill is now an
  active-edge scanline fill, so its work goes with the crossings, not
  outline points x rows.
- **A filled map:** land (every state and province outline) is filled in
  dark sage and lakes in deep blue, straight into the canvas with a
  scanline fill; the sea is what's left. The bright blue coast and lake
  lines are now a fine 1 px edge, rivers a softer blue, and the state
  letters a shade lighter than the land.
- **Buttons like keys:** every big button (the two side buttons, the
  popup's Yes / Not now, + and -, Wi-Fi setup) has a face lit from above
  (45% lighter at the top), a soft white gloss over its top, a thick
  darker side along its bottom (5 to 10 px), a crisp dark outline and a
  deep shadow. Pressed, the key goes down onto its side and darkens
  (`button_paint` in ui_widgets.c). The side buttons and + / - lost their
  white frames for it.
- **Fixed: the settings page restarted the board.** Opening it (and so
  every Pretend / Test / Save, which come back to it) crashed the web
  server: it asked which update had failed, which maps the OTA data, and
  ESP-IDF won't map flash from a task whose stack is in PSRAM
  (`assert failed: esp_cache_freeze_caches_disable_interrupts`). The same
  would have stopped an update over Wi-Fi (`esp_ota_begin`, `esp_ota_end`,
  `esp_ota_set_boot_partition`) and the "keep it" at the end of an
  update's trial. Those calls now run on a short-lived task with its stack
  in internal RAM (`internal_stack.c`). A restart also wiped any running
  test, which is why the test aircraft never showed.
- **A Plane Radar mirror tab left open** (it asks for `/data.json` every
  second) no longer fills the log with 404 warnings: one line says so, the
  requests get a quiet "410 Gone", and a reloaded `/mirror` goes to the
  settings page.
- **Wi-Fi setup by hand:** hold the Weather window's clock for 10 seconds
  (silent for 4, then a countdown; letting go cancels) to bring up the
  QR code screen any time, even with no network. The old Wi-Fi is kept,
  with the 15-minute fallback.
- **Test with a real aircraft** (settings page): follow any aircraft by
  its hex code as Gary for an hour, in N40CQ's place (`gary_test`, `/test`).
  Until it flies, the window and the page say what has been heard of it
  (not yet, on the ground, flying), and the log has a line each time.
  For a test or the pretend flight, the popup comes once whatever (night,
  snoozed, or Where's Gary? open); for real, the log says why it waits.
  Tried first on the PC with N206BZ (Breeze A220) climbing out of Albany,
  15 Dec 20:27 New York time: 47 real positions, one new flight, the popup
  and the map all as expected.
- **Bigger windows, slimmer buttons:** windows 600 to 640 px wide, buttons
  192 to 152 px (text 40 to 32 pt); the map, the forecast cards and the
  Planes side panel use the extra room.
- **An aeroplane at the head of Gary's track**, pointing along it (orange
  flying, grey landed): a glider for N177RF, a motor-glider with a
  propeller for the Pipistrel (Gary chose them from six). The track is
  thinner (3 px, was 4).
- **New York's time on the Weather window**, under the clock
  ("New York 8:25 pm"); the clock is a little smaller (208 px) to make room.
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
- Map data: North America only, no world outline: 377 KB to 163 KB
  (then 1:10m detail, below: about 1 MB).
- Airport table: Britain, the US and Canada only (2,187 airports, from 18,000).
- Gone: the AWOS feed and METAR text reader (5B2 only, never used for EGBB),
  TAF, visibility, cloud and pressure parsing; the radar's selection halo
  (nothing can be selected); the glider colour bands (no OGN traffic on
  the radar); demo traffic, airport presets and other unused helpers.
- **Wind arrow removed from the Planes window**, and with it EGBB's METAR
  (weather.c, wx.c and aviationweather.gov), the green "favoured" runway
  and the amber tailwind colour. The runway in use stays: it comes from
  the traffic (runway_use.c), not the weather.
- Firmware: 2.98 MB to 2.24 MB.
