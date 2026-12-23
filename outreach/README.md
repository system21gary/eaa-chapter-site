# Outreach

Material about the chapter website that isn't part of it. Nothing here is
served, the app doesn't reference it, and it is left out of the Docker image
(`.dockerignore`). If the chapter ever takes the repository over, this is the
one directory to drop.

| | |
|---|---|
| `website-marketing-collateral/` | The demo-night slide deck and the hosting-cost explorer behind its cost slide. |
| `meetings/` | Meeting notes: talking points and action items, PDF plus the HTML it was printed from. |
| `ideas/` | Ideas for discussion with chapter officers: nothing in them is built. |

## Website marketing collateral

### `demo-night-slides.html`

A 17-slide deck used to present the site at the December 2026 chapter meeting:
why the members built their own site rather than renting one, a walkthrough of
the public side, the Members Corner and officer tools, public versus
members-only, privacy, "no passwords stored", server-side security, backups, a
hosting-cost slide (normal month, pancake-breakfast month, 4× photos forecast)
and the ask. Written for a non-technical audience.

It is one self-contained file: every image (logo, watermark, breakfast cartoon)
is embedded as base64, so it can be copied anywhere and opened in Chrome or
Edge on its own. To change an image, re-embed it from `../../public/img` as a
data URI.

| Key | |
|---|---|
| → / Space / PageDown / click | next slide (presentation clickers work) |
| ← / PageUp | back |
| F | full screen |
| N | speaker notes |
| Home / End | first / last |

Ctrl+P (landscape) prints one slide per page as a paper backup. Cost figures
come from the November 2026 Fly.io invoice ($6.30) and the list prices in the
cost explorer; edit the `data-costs` attributes on slide 13 if they change.

### `eaa-flyio-cost-explorer.html`

An interactive calculator for the monthly Fly.io + Tigris bill: sliders for
traffic, page weight, storage, disk and requests, plus one-tap "what if"
scenarios. Prices as checked on December 3, 2026.

## Meeting notes

`meetings/YYYY-MM-DD-meeting-notes.html` is the source and the `.pdf` beside it
is what gets shared. Short talking points and action items rather than formal
minutes, styled like the site (header band, amber headings, the chapter logo
embedded). US English, US date order.

To make a PDF after editing the HTML, open it in Chrome or Edge, press Ctrl+P,
choose Save as PDF, Letter, with **Background graphics** switched on.

**This repository is public.** Meeting notes name members and mention chapter
finances; keep anything that shouldn't be public in the site's members-only
Documents section instead.

## Ideas

### `ideas/2026-12-member-involvement-ideas.html`

Ten ideas for after the 1 January 2027 launch, written to share with a chapter
officer for their view on what to do next: things the site can run by itself so
members get involved without it becoming work for anyone (build milestones,
Tool Locker "wanted" posts, empty seats on fly-outs, Ask a Tech Counselor, a
newsletter the site drafts, event photo uploads, an airport passport, photo of
the month, build updates by email, a minutes helper). Each idea has
Yes / Maybe / Not now buttons, and a box at the end turns the picks into a
reply to paste into an email. One self-contained file (the chapter badge is
embedded); open it in any modern browser. Ctrl+P prints it without the buttons.
