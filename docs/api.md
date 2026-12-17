# EAA Chapter 1699 site: the fly-ins API

For programs that add fly-ins to the members' Fly-outs calendar, such as an
editor's own AI assistant running a weekly search. The same page, with the
site's real address filled in, is at **Admin tools → API keys**
(`/members/admin/api-keys`). That is also where keys are made and revoked.

Live base address: `https://eaa-chapter-site-lfhcfw.fly.dev/api`

## Keys

- An admin makes a key on the API keys page, naming what it is for. The key
  (`eaa1699_…`) is shown **once**. The site stores only its SHA-256 hash.
- Send it on every request as `Authorization: Bearer <key>`, or
  `X-API-Key: <key>`.
- A revoked key stops working at once. The fly-ins it added stay.
- 60 requests a minute per address.

Events a key adds are **Found online** (source `list`) with no member as
their creator. Editors see the key's name on the event, and the log
records each call (`api.flyin.*`).

## Endpoints

| Method and path | Does |
|---|---|
| `GET /api/fly-ins?from=YYYY-MM-DD&to=YYYY-MM-DD` | Lists everything on the Fly-outs calendar in that range (default: today to a year ahead), hidden events and members' trips included, so duplicates can be skipped. |
| `GET /api/fly-ins/<id>` | One fly-in. |
| `POST /api/fly-ins` | Adds one fly-in (JSON, below). |
| `DELETE /api/fly-ins/<id>` | Removes a fly-in this key added (204). Others: 403. |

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
| 422 | `{"status":"rejected","error"}` | Already happened, or over the radius (200 miles from 4B0). |
| 400 / 401 / 415 / 429 | `{"error"}` | Bad JSON / no or revoked key / not JSON / too many requests. |

### Example

```sh
curl -X POST https://eaa-chapter-site-lfhcfw.fly.dev/api/fly-ins \
  -H "Authorization: Bearer $EAA1699_API_KEY" \
  -H "Content-Type: application/json" \
  -d '{"title":"Pancake breakfast fly-in","date":"2027-06-12","time":"8:00 am","airport":"KSCH","link":"https://example.org/fly-in"}'
```
