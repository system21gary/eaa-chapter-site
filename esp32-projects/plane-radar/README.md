# ESP32 Plane Radar

A live plane radar on a Waveshare ESP32-S3 4.3" touch screen, built over 25
lessons (Jira epic GJA-1007). The firmware, version 1.0, is in
[projects/radar](projects/radar): its README is the owner's guide.

The lessons below are each a single self-contained HTML file: open one in
any browser, no internet or install needed. (Until December 2026 this folder was
`docs/esp32-plane-radar`; lessons written before then say so.)

| Lesson | Jira | File |
|---|---|---|
| 01 Welcome to ESP32: code, compile, install and test | GJA-1008 | [lesson-01-welcome-to-esp32.html](lesson-01-welcome-to-esp32.html) |
| 01a Install and configure the ESP-IDF extension (v5.5.2) | GJA-1008 | [lesson-01a-install-esp-idf.html](lesson-01a-install-esp-idf.html) |
| 01b Git for this project, plus the "wrong repo" fix | GJA-1008 | [lesson-01b-git-basics.html](lesson-01b-git-basics.html) |
| 03 Make it yours: name on screen, Screen off, brightness remembered in NVS | GJA-1010 | [lesson-03-make-it-yours.html](lesson-03-make-it-yours.html) |
| 04 Get online: Wi-Fi, FreeRTOS tasks, a UI message queue, reconnecting with backoff | GJA-1011 | [lesson-04-get-online.html](lesson-04-get-online.html) |
| 05 Side quest: a Zulu + local desk clock (SNTP, time zones, 12/24 h, night mode) | GJA-1012 | [lesson-05-desk-clock.html](lesson-05-desk-clock.html) |
| 06 Debug like a pro: log levels, memory report, crash and watchdog demos, core dumps, Git habits | GJA-1013 | [lesson-06-debug-like-a-pro.html](lesson-06-debug-like-a-pro.html) |
| 07 The radar layout: four panes, Settings panel, a traffic module (traffic.c/.h), flight list and detail | GJA-1014 | [lesson-07-radar-layout.html](lesson-07-radar-layout.html) |
| 08 Draw the radar: a PSRAM canvas, rings/ticks/compass, a 4 s sweep, frame timing | GJA-1015 | [lesson-08-draw-the-radar.html](lesson-08-draw-the-radar.html) |
| 09 Traffic on the radar: lat/lon maths (geo.c), icons along track, altitude colours, edge dots, radar/list selection | GJA-1016 | [lesson-09-traffic-on-the-radar.html](lesson-09-traffic-on-the-radar.html) |
| 10 Airport picker: corner code button, presets, typed ICAO/IATA codes, confirm by name, Recent, re-centre | GJA-1017 | [lesson-10-airport-picker.html](lesson-10-airport-picker.html) |
| 11 Live ADS-B on the desktop: adsb.fi v3 (nm!), parsing, privacy, checking against adsb.fi's own distances | GJA-1018 | [lesson-11-live-adsb-desktop.html](lesson-11-live-adsb-desktop.html) |
| 12 Live ADS-B on the board: HTTPS background task, cJSON parser, queue hand-off, live list and radar, STALE, adsb.fi credit, bigger app partition | GJA-1019 | [lesson-12-live-adsb-on-board.html](lesson-12-live-adsb-on-board.html) |
| 13 Smooth motion: measure repainted pixels, fix the sweep (3x less repainting), dead reckoning, sweep glow, 3-minute trails, label turns | GJA-1020 | [lesson-13-smooth-motion.html](lesson-13-smooth-motion.html) |
| 14 Routes, honestly: hexdb.io lookups (desktop prototype, then the board), a cache, a fit check against position, two-page detail pane | GJA-1021 | [lesson-14-routes.html](lesson-14-routes.html) |
| 15 The Movements board: a state machine for arrivals and departures, tested on a real recording, in the adsb task, Movements tab | GJA-1022 | [lesson-15-movements.html](lesson-15-movements.html) |
| 16 Meet the Open Glider Network: APRS beacons, the flag byte, privacy, live captures (desktop), the 5B2 receiver question | GJA-1023 | [lesson-16-ogn.html](lesson-16-ogn.html) |
| 17 Gliders on the radar: an OGN socket task, a C APRS parser (fuzzed), the Devices Database and privacy rules, ADS-B/OGN/Both, glider icons, 5 and 15 nm | GJA-1024 | [lesson-17-gliders.html](lesson-17-gliders.html) |
| 18 Any airport, remembered: a table generated from OurAirports (7,550 airports with runway diagrams, flash budget), saved in NVS, Movements held at one airport, runways at the radar centre, tap an arriving flight | GJA-1025 | [lesson-18-airports.html](lesson-18-airports.html) |
| 19 Set it up from a phone: a captive portal (SoftAP, a DNS that always answers, QR code), Wi-Fi saved in NVS, a LAN-only settings page (site profiles, HOME, night hours), planeradar.local | GJA-1026 | [lesson-19-setup-portal.html](lesson-19-setup-portal.html) |
| 20 Production resilience: the task watchdog restarts a frozen board, per-task patience for network tasks (health.c), restart reasons in RTC memory, a banner when data stops, night dim or screen off per site, OTA updates from the settings page with rollback (two 4 MB slots), a deliberate bad build | GJA-1027 | [lesson-20-resilience.html](lesson-20-resilience.html) |
| 21 The web mirror: the board publishes its picture as JSON once a second (mirror_json.c, fuzzed), /data.json on the LAN, and a mirror page built into the firmware (EMBED_TXTFILES) that redraws radar, list and Movements with the board's own maths at any size, from phone to TV; Stage 3 (Gary's requests): a halo twice the icon, the airline (adsbdb.com), a second route source, a full page per aircraft, route-lookup counters | GJA-1028 | [lesson-21-web-mirror.html](lesson-21-web-mirror.html) |
| 22 History and replay: the radar pushes its picture every 10 s (outbound, with a token) to a Node + SQLite server (projects/radar-server, no dependencies): replay with gaps shown as gaps, a searchable movements archive, one aircraft's history, stats; privacy-blocked aircraft never sent; remote viewing over Tailscale | GJA-1029 | [lesson-22-history.html](lesson-22-history.html) |
| 23 Weather at the airport: METAR and TAF from aviationweather.gov every 10 minutes (weather.c, a C parser in wx.c, fuzzed), the nearest report within 50 nm when a field has none, headwind and crosswind on every runway from its true direction (the airport table now carries runway headings), a Wx tab, the chip coloured by flight category, a wind arrow and the favoured runway on the radar and the mirror. Lesson 22 is written but was skipped | ticket 23, Jira key to come | [lesson-23-weather.html](lesson-23-weather.html) |
| 24 Runway in use: which runway they are really using, worked out from the traffic (runway_use.c, pure C, fuzzed and replayed against 45 minutes of real traffic at four airports): aircraft lined up on final or climbing away count, the last four movements vote; "In use: 33, 2 kt tailwind" on the Wx tab, the name and a threshold bar on the radar and the mirror; the airport table now has each runway's position and length. Gary's request after Lesson 23 | ticket 24 (not in Jira) | [lesson-24-runway-in-use.html](lesson-24-runway-in-use.html) |
| 25 The airport's own weather station: 5B2's AWOS every minute from SAI's web feed, read by a new METAR reader (metar.c, checked against aviationweather.gov's decoding of 14,224 reports, fuzzed) instead of Albany's report 18 nm away; the TAF still from the neighbour, named; "M" minutes skipped, back to the neighbour after 20 minutes without news; the Wx tab keeps its scroll place; on the mirror too. Gary's request after Lesson 24 | ticket 25 (not in Jira) | [lesson-25-awos.html](lesson-25-awos.html) |

The lessons end at 25. Version 1.0 (main.c split by part, the board's health at
`/health`, a name for the router, the owner's guide) went straight into the
code, without a lesson: see `projects/radar/RELEASE-NOTES.md`.

## Firmware projects

| Project | Jira | Folder |
|---|---|---|
| hello: first program (greeting, chip facts, countdown) | GJA-1008 | [projects/hello](projects/hello) |
| radar: the Plane Radar firmware, **version 1.0**: built over the lessons from Waveshare's 4.3B LVGL v8 demo (tag `skeleton-v0`). Its README is the owner's guide; changes since the lessons are in its RELEASE-NOTES.md | GJA-1008 onwards | [projects/radar](projects/radar) |
| adsb-desktop: Node.js prototypes: the ADS-B feed (adsb.mjs), route lookups (routes.mjs), movements (movements.mjs), OGN (ogn.mjs), weather (weather.mjs), the runway in use (runways.mjs) and an airport's own weather station (awos.mjs, metar.mjs); no packages, Node 18+ | GJA-1018, GJA-1021 to GJA-1024, tickets 23 to 25 | [projects/adsb-desktop](projects/adsb-desktop) |
| radar-server: the history server: the radar pushes to it; replay, movements archive, aircraft history, stats; Node 23.4+ built-in SQLite, no packages | GJA-1029 | [projects/radar-server](projects/radar-server) |

Open each project folder on its own in VS Code (File, Open Folder) so the ESP-IDF extension recognises it.

None of this is part of the chapter website: the site serves only `public/`,
and `esp32-projects/` is left out of its Docker image (`.dockerignore`).

## Building in a CoderFlow task container

Task containers start without ESP-IDF. To install ESP-IDF v5.5.2 for the
ESP32-S3 (about 5 minutes, safe to re-run), see
[../container/RUNBOOK.md](../container/RUNBOOK.md) or just run, from the repo root:

```bash
bash esp32-projects/container/setup-esp-idf.sh
```

The container cannot reach the board over USB: build there, flash from the PC.
