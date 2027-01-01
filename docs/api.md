# EAA Chapter 1699 site: the API

Two parts, each needing a key made for it: **fly-ins**, and the monthly
[**newsletter**](#newsletter).

The fly-ins part is for programs that add fly-ins to the members' Fly-outs calendar, such as an
editor's own AI assistant running a weekly search. The same page, with the
site's real address filled in, is at **Admin tools → API keys**
(`/members/admin/api-keys`). That is also where keys are made and revoked.

Live base address: `https://eaa1699.org/api`

**Machine-readable:** `GET /api/openapi.json` (OpenAPI 3.1, no key needed,
written by hand in `src/lib/api-openapi.js`; keep it in step with this page).

**Distance limit:** fly-ins further than `FLYIN_RADIUS_MILES` statute miles
(straight line) from 4B0, South Albany Airport, are refused. It is set in
fly.toml `[env]` (production: **230**, about 200 nautical miles; the code's
default is also 230) and read once when the server starts, so a change takes a
deploy. It applies to new POSTs, PATCHes that move an event, and held events
being placed. Events already on the calendar are never re-checked.

## Keys

- An admin makes a key on the API keys page, naming it and choosing its one
  purpose: fly-ins or the newsletter. (Keys made before January 2027 are all
  for fly-ins.) The President, who need not be an admin, can open the same page
  to make newsletter keys. A key belongs to whoever made it. The key
  (`eaa1699_…`) is shown **once**. The site stores only its SHA-256 hash.
- Send it on every request as `Authorization: Bearer <key>`, or
  `X-API-Key: <key>`.
- A revoked key stops working at once. The fly-ins it added stay.
- A revoked key can then be deleted from the page, one at a time or all at once.
  Its fly-ins still stay, but no longer say which key added them. The activity
  log keeps the key's name.
- 60 requests a minute per address.

Events a key adds are **Found online** (source `list`) with no member as
their creator. Editors see the key's name on the event, and the log
records each call (`api.flyin.*`).

## Endpoints

| Method and path | Does |
|---|---|
| `GET /api/fly-ins?from=YYYY-MM-DD&to=YYYY-MM-DD&airport=ID` | Lists everything on the Fly-outs calendar in that range (default: today to a year ahead), hidden events and members' trips included, so duplicates can be skipped. `airport` (optional, case-insensitive) keeps only events at that identifier; none is `200` with `count: 0`. |
| `GET /api/fly-ins/check?airport=ID&date=YYYY-MM-DD` | Read-only pre-flight, below. |
| `GET /api/fly-ins/<id>` | One fly-in. |
| `POST /api/fly-ins` | Adds one fly-in (JSON, below). |
| `PATCH /api/fly-ins/<id>` | Changes a fly-in this key added, below. Others: 403. |
| `DELETE /api/fly-ins/<id>` | Removes a fly-in this key added (204). Others: 403. |
| `GET /api/openapi.json` | This API as OpenAPI 3.1. No key needed. |

### POST body

```json
{
  "title": "Pancake breakfast fly-in",
  "date": "2027-06-12",
  "time": "8:00 am",
  "end_date": "2027-06-13",
  "airport": "KSCH",
  "airport_name": "Schenectady County Airport",
  "town": "Schenectady",
  "state": "NY",
  "event_type": "Pancake breakfast",
  "link": "https://…",
  "details": "One or two sentences."
}
```

- **Required:** `title`, `date`, `link`.
- **Times:** US Eastern, typed as a person would ("8:00 am", "08:00").
- **Distance:** worked out by the site from its own airport table. A
  `distance` field is ignored.
- **Checks:** the same as for an imported list (`src/lib/flyin-import.js`).

### Answers

| Status | Body | Meaning |
|---|---|---|
| 201 | `{"status":"added","id","airport","distance_mi","page_url","warnings"}` | On the calendar. |
| 200 | `{"status":"duplicate","id","message","page_url"}` | Already listed (same day and airport, or the same title). Nothing added. |
| 202 | `{"status":"held","id","message"}` | The site could not place it, so it's added hidden for an editor to check on the Fly-outs feeds page. |
| 422 | `{"status":"invalid","error","errors"}` | A field is missing or wrong. `errors` names each one. |
| 422 | `{"status":"rejected","error"}` | Already happened, or over the distance limit ("212 miles from 4B0, over the 200-mile limit."). |
| 400 / 401 / 415 / 429 | `{"error"}` | Bad JSON / no or revoked key / not JSON / too many requests. |

### PATCH: change one

Send any of the POST fields. Fields left out keep their value; `null` clears
an optional one (and makes a required one invalid). The result is checked
again as a POST is, and on any refusal **nothing changes**:

| Status | Body | Meaning |
|---|---|---|
| 200 | `{"status":"updated","id","page_url","warnings","event"}` | Saved. `event` is the same shape as `GET /api/fly-ins/<id>`. The id and page stay the same. |
| 200 | `{"status":"duplicate","id","message","page_url"}` | The change would make it the same as another event (same day and airport, or same title); `id` is the other one's. |
| 202 | `{"status":"held","id","message","page_url","event"}` | Saved, but the site cannot place it, so it is (or stays) hidden. |
| 422 | `{"status":"invalid","error","errors"}` | A required field missing or a date in the past. |
| 422 | `{"status":"rejected","error"}` | The new place is over the distance limit. |
| 403 / 404 | `{"error"}` | Another key's event / no such id. |

- **Place and distance** are worked out again only when `airport`,
  `airport_name`, `town` or `state` is sent, or the event is held. An edit
  that does not touch them keeps the stored distance, even if the limit has
  since been lowered.
- **Held events:** a PATCH adding `town` and `state` (or an `airport`) places
  it. Placed within the limit: shown, `200 updated`. Still not placeable:
  `202 held`. Placed but too far: `422 rejected`, unchanged. Editors can still
  approve held events on the Fly-outs feeds page as before.
- **The location is stored as one line** ("Airport name, Town, ST"). Sending
  any of `airport_name`, `town`, `state` rebuilds it from the ones sent, so
  send each one you want kept. `airport` alone keeps the line as it is.

### Check: pre-flight

`GET /api/fly-ins/check?airport=KLNS` gives the site's own answer, and changes
nothing:

```json
{"airport":"KLNS","airport_name":"Lancaster Airport","town":"Lancaster","state":"PA","distance_mi":212,"limit_mi":230,"within_limit":true}
```

Add `&date=YYYY-MM-DD` to also ask whether an event at that airport (any of
its identifiers, so LNS or KLNS) is already listed that day:
`"duplicate":{"exists":true,"id":12}` or `"duplicate":{"exists":false}`.
An airport the site does not know (its table holds airports within 450
miles of 4B0) is **`422 {"status":"invalid","error":"Unknown airport"}`**, as
is a missing `airport` or a bad `date`.

### Example

```sh
curl -X POST https://eaa1699.org/api/fly-ins \
  -H "Authorization: Bearer $EAA1699_API_KEY" \
  -H "Content-Type: application/json" \
  -d '{"title":"Pancake breakfast fly-in","date":"2027-06-12","time":"8:00 am","airport":"KSCH","link":"https://example.org/fly-in"}'
```

## Newsletter

For the President to work on the monthly newsletter from their own AI
assistant. The calls act on the month's current newsletter: this month's or,
from 9 PM Eastern on the last day of a month, next month's.

| Method and path | Does | Whose key |
|---|---|---|
| `GET /api/newsletter` | Reads it. `status` is `none` if the month has no draft yet. | President or an admin |
| `PUT /api/newsletter/message` | Puts the message in place of the placeholder, making the draft first if there is none. | President or an admin |
| `POST /api/newsletter/sample` | Emails a sample to the key's owner only. | President or an admin |
| `POST /api/newsletter/approve` | Approves it and **sends it to members at once**. | **The President's only** |

- **Ownership is checked on every call**, against who holds the office at that
  moment. When somebody else becomes President, the old key stops approving.
  Administrators cannot make a key for the President: a key is shown only to
  the person who makes it.
- **Message:** `{"message": "..."}`, Markdown, up to 10,000 characters. No
  greeting or sign-off; the email adds them. `201` if the draft was made,
  `200` if it was there. If a message has already been written: `409`, with the
  present one in `message`, and nothing changes unless `"replace": true` is sent.
- **Approve:** `{"revision": 7}`, the number from the last read or save. If
  anything changed since: `409`, nothing sent. Placeholder still there: `422`.
  Sending paused on the site: `202`, and it goes out on Resume. It is never
  sent twice.
- Each call is in the activity log (`api.newsletter.*`), and edits and approvals
  show in the newsletter's own history as made through the API.

For the President: [EAA1699-President-Newsletter-AI-Guide.pdf](EAA1699-President-Newsletter-AI-Guide.pdf)
explains all this in plain language and holds a ready-made prompt; the PDF can
be attached to an AI chat as it is. Its source is
`president-newsletter-ai-guide.html` (print to PDF from Chrome). Update both
when these calls change.

Suggested instruction for the assistant: *"Write the message, send me a sample,
and approve the newsletter only after I have read the sample and told you to
send it."*
