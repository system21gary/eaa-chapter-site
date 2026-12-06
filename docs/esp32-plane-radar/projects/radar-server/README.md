# radar-server: the Plane Radar's history (ticket 22, GJA-1029)

The radar sends what it sees here every 10 s. This keeps it in one SQLite
file and shows it: **Replay** any moment, the **Movements** archive, one
**Aircraft**'s history, and **Stats**. Lesson 22 walks through it.

* Node 23.4 or newer (built-in SQLite). Nothing to install.
* `node server.mjs`: starts on port 8080, makes `token.txt` (the secret
  for the radar's settings page) the first time.
* `node demo.mjs`, then `node server.mjs --demo`: a pretend day, to look
  around before the radar sends anything.
* `node test.mjs`: the tests.

Positions are kept 90 days, movements for ever. Privacy-blocked aircraft
never arrive (the radar leaves them out). Read-only to everyone; only a
request with the token can add to it. Reach it from away from home over a
VPN (Tailscale), never by opening a port on your router.
