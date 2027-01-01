/**
 * The API (src/routes/api.js and api-newsletter.js) described as OpenAPI 3.1, served at
 * /api/openapi.json. Written by hand: keep it in step with the routes and with
 * docs/api.md. `server` is the site's /api address; `limit` the distance limit
 * in force (FLYIN_RADIUS_MILES).
 */
export function openApi({ server, limit }) {
  const ref = (name) => ({ $ref: `#/components/schemas/${name}` });
  const body = (schema) => ({ content: { 'application/json': { schema } } });
  const answer = (description, schema) => ({ description, ...(schema ? body(schema) : {}) });
  const err = (description) => answer(description, ref('Error'));
  const id = { name: 'id', in: 'path', required: true, schema: { type: 'integer' } };
  const common = { 401: err('No key, or a revoked one.'), 429: err('Over 60 requests a minute.') };
  const writable = {
    title: { type: ['string', 'null'], maxLength: 160 },
    date: { type: ['string', 'null'], format: 'date', description: 'YYYY-MM-DD, chapter (US Eastern) date.' },
    time: { type: ['string', 'null'], description: 'Start time, US Eastern, typed as a person would: "8:00 am", "08:00". Blank or null: all day.' },
    end_date: { type: ['string', 'null'], format: 'date', description: 'Last day of a multi-day event.' },
    airport: { type: ['string', 'null'], description: 'FAA or ICAO identifier, e.g. KSCH, 5B2.' },
    airport_name: { type: ['string', 'null'] },
    town: { type: ['string', 'null'] },
    state: { type: ['string', 'null'], description: 'Two-letter state or province.' },
    event_type: { type: ['string', 'null'], description: 'Put before the details unless the title already says it.' },
    link: { type: ['string', 'null'], format: 'uri', description: 'http(s) page where the event was found.' },
    details: { type: ['string', 'null'], maxLength: 2000 },
    notes: { type: ['string', 'null'], description: 'Same as details (details wins if both are sent).' },
  };

  return {
    openapi: '3.1.0',
    info: {
      title: 'EAA Chapter 1699 API',
      version: '2027-01-01',
      description:
        'Two parts, each needing a key made for it: fly-ins, and the monthly newsletter. ' +
        `Fly-ins: adds fly-ins to the members' Fly-outs calendar. Distance is straight-line statute miles from 4B0 (South Albany Airport), worked out by the site; ` +
        `any distance sent is ignored. The limit is the server setting FLYIN_RADIUS_MILES (default 230), read when the server starts; it is ${limit} miles now. ` +
        'Duplicates: same chapter date and same airport, or same date and the same title. 60 requests a minute.',
    },
    servers: [{ url: server }],
    security: [{ bearer: [] }],
    paths: {
      '/openapi.json': {
        get: { summary: 'This description', security: [], responses: { 200: { description: 'OpenAPI 3.1 JSON.' } } },
      },
      '/newsletter': {
        get: {
          summary: "Read the month's current newsletter. Read it before approving: the revision is needed",
          responses: { 200: answer('The newsletter, or status "none" when the month has no draft yet.', ref('Newsletter')), 403: err('Not a newsletter key, or its owner may not work on the newsletter.'), ...common },
        },
      },
      '/newsletter/message': {
        put: {
          summary: "Write the President's message into the draft (making the draft first if there is none)",
          requestBody: {
            required: true,
            ...body({
              type: 'object',
              required: ['message'],
              properties: {
                message: { type: 'string', minLength: 1, maxLength: 10000, description: 'Markdown. No greeting or sign-off: the email adds "Hi <name>," before it and the signature after it.' },
                replace: { type: 'boolean', default: false, description: 'Needed to overwrite a message that is already there. Ask the President first.' },
              },
            }),
          },
          responses: {
            200: answer('Saved into the existing draft.', ref('Newsletter')),
            201: answer('The draft was made, and the message saved into it.', ref('Newsletter')),
            409: err('A message is already there (it is in "message"), or this newsletter has been sent or skipped. Nothing changed.'),
            422: err('No message, or too long.'),
            403: err('Not a newsletter key, or its owner may not work on the newsletter.'),
            400: err('Bad JSON.'),
            415: err('Not JSON.'),
            ...common,
          },
        },
      },
      '/newsletter/sample': {
        post: {
          summary: "Email a sample to the key's owner, and to nobody else",
          responses: {
            202: answer('On its way. "sent_to" says where, "revision" which wording.', { type: 'object', properties: { status: { const: 'sample_sent' }, sent_to: { type: 'string' }, revision: { type: 'integer' } } }),
            404: err('No draft yet.'),
            409: err('Already sent, or skipped.'),
            403: err('Not a newsletter key, or its owner may not work on the newsletter.'),
            ...common,
          },
        },
      },
      '/newsletter/approve': {
        post: {
          summary: 'Approve the newsletter and send it to members at once. CANNOT BE UNDONE: only when the President has said to send it',
          description: 'Only for a key made by the person who is President now. The revision must be the current one, so wording nobody has seen is never sent.',
          requestBody: { required: true, ...body({ type: 'object', required: ['revision'], properties: { revision: { type: 'integer', description: 'From the last read, save or sample.' } } }) },
          responses: {
            200: answer('Sent.', ref('Newsletter')),
            202: answer('Approved, but all sending is paused on the site. It goes out when an administrator resumes.', ref('Newsletter')),
            403: err("Not the President's own key."),
            404: err('No draft yet.'),
            409: err('It changed since that revision, or has been sent, approved or skipped. Nothing sent.'),
            422: err('No revision given, or the placeholder is still there instead of a message. Nothing sent.'),
            400: err('Bad JSON.'),
            415: err('Not JSON.'),
            ...common,
          },
        },
      },
      '/fly-ins': {
        get: {
          summary: 'Everything on the calendar in a date window (hidden events and members\' trips included)',
          parameters: [
            { name: 'from', in: 'query', schema: { type: 'string', format: 'date' }, description: 'Default today.' },
            { name: 'to', in: 'query', schema: { type: 'string', format: 'date' }, description: 'Default a year ahead.' },
            { name: 'airport', in: 'query', schema: { type: 'string' }, description: 'Only events at this identifier, case-insensitive. No match is count 0.' },
          ],
          responses: {
            200: answer('The list.', { type: 'object', properties: { from: { type: 'string' }, to: { type: 'string' }, airport: { type: 'string' }, count: { type: 'integer' }, events: { type: 'array', items: ref('Event') } } }),
            400: err('from or to is not a date.'),
            ...common,
          },
        },
        post: {
          summary: 'Add one fly-in',
          requestBody: { required: true, ...body({ type: 'object', required: ['title', 'date', 'link'], properties: writable }) },
          responses: {
            201: answer('Added.', ref('Added')),
            200: answer('Already on the calendar; nothing added.', ref('Duplicate')),
            202: answer('Could not be placed: stored hidden for an editor (or a PATCH with town/state/airport) to resolve.', ref('Held')),
            422: answer('status "invalid" (missing or wrong fields) or "rejected" (already happened, or over the distance limit).', ref('Refused')),
            400: err('Bad JSON.'),
            415: err('Not JSON.'),
            ...common,
          },
        },
      },
      '/fly-ins/check': {
        get: {
          summary: 'Read-only pre-flight: the site\'s place and distance for an airport, and optionally whether that date is taken there',
          parameters: [
            { name: 'airport', in: 'query', required: true, schema: { type: 'string' } },
            { name: 'date', in: 'query', schema: { type: 'string', format: 'date' } },
          ],
          responses: {
            200: answer('Where it is.', {
              type: 'object',
              properties: {
                airport: { type: 'string' },
                airport_name: { type: 'string' },
                town: { type: ['string', 'null'] },
                state: { type: ['string', 'null'] },
                distance_mi: { type: 'integer' },
                limit_mi: { type: 'integer' },
                within_limit: { type: 'boolean' },
                duplicate: { type: 'object', description: 'Only with ?date=. An event at this airport (any of its identifiers) on that date.', properties: { exists: { type: 'boolean' }, id: { type: 'integer' } } },
              },
            }),
            422: answer('No airport given, a bad date, or "Unknown airport" (not in the site\'s table of airports within 450 miles).', ref('Refused')),
            ...common,
          },
        },
      },
      '/fly-ins/{id}': {
        get: { summary: 'One fly-in', parameters: [id], responses: { 200: answer('The event.', ref('Event')), 404: err('No such id.'), ...common } },
        patch: {
          summary: 'Change a fly-in this key added',
          description:
            'Send any of the POST fields; those left out keep their value, null clears an optional one. Checked again as a POST is; on 422 or duplicate nothing changes. ' +
            'Place and distance are worked out again only when airport, airport_name, town or state is sent, or the event is held. ' +
            'The stored location is one line ("Airport name, Town, ST"): sending any of airport_name, town or state rebuilds it from the ones sent, so send all three that should stay.',
          parameters: [id],
          requestBody: { required: true, ...body({ type: 'object', properties: writable }) },
          responses: {
            200: answer('status "updated" (with the event), or "duplicate" naming the other event\'s id (nothing changed).', { oneOf: [ref('Updated'), ref('Duplicate')] }),
            202: answer('Saved, but the place could not be worked out: held, hidden.', ref('Held')),
            422: answer('"invalid" (missing fields, past date) or "rejected" (over the distance limit). Nothing changed.', ref('Refused')),
            403: err('Added by someone else.'),
            404: err('No such id.'),
            400: err('Bad JSON.'),
            415: err('Not JSON.'),
            ...common,
          },
        },
        delete: { summary: 'Remove a fly-in this key added', parameters: [id], responses: { 204: { description: 'Removed.' }, 403: err('Added by someone else.'), 404: err('No such id.'), ...common } },
      },
    },
    components: {
      securitySchemes: { bearer: { type: 'http', scheme: 'bearer', description: 'An eaa1699_… key from Admin tools → API keys. X-API-Key: <key> also works.' } },
      schemas: {
        Error: { type: 'object', properties: { error: { type: 'string' } } },
        Newsletter: {
          type: 'object',
          properties: {
            status: { enum: ['none', 'draft', 'approved', 'sending', 'sent', 'cancelled'] },
            month: { type: 'string', description: 'YYYY-MM' },
            title: { type: 'string' },
            subject: { type: 'string' },
            revision: { type: 'integer', description: 'Goes up with every change.' },
            message: { type: ['string', 'null'], description: "The President's message (Markdown); null when not written yet." },
            needs_message: { type: 'boolean', description: 'True while the placeholder is there.' },
            sections: { type: 'array', items: { type: 'object', properties: { heading: { type: 'string' }, markdown: { type: 'string' } } } },
            recipients: { type: 'integer', description: 'How many members it went to, or would go to now.' },
            sent_at: { type: ['string', 'null'] },
            can_approve: { type: 'boolean', description: 'Whether this key could approve it.' },
            page_url: { type: 'string' },
          },
        },
        Event: {
          type: 'object',
          properties: {
            id: { type: 'integer' },
            title: { type: 'string' },
            date: { type: 'string', format: 'date' },
            time: { type: ['string', 'null'], description: 'HH:MM, US Eastern; null for all day.' },
            end_date: { type: ['string', 'null'], format: 'date' },
            airport: { type: ['string', 'null'] },
            location: { type: ['string', 'null'] },
            distance_mi: { type: ['integer', 'null'] },
            link: { type: ['string', 'null'] },
            details: { type: ['string', 'null'] },
            source: { enum: ['member_trip', 'calendar_feed', 'found_online'] },
            added_by_this_key: { type: 'boolean' },
            hidden: { type: 'boolean' },
            page_url: { type: 'string' },
          },
        },
        Added: { type: 'object', properties: { status: { const: 'added' }, id: { type: 'integer' }, airport: { type: ['string', 'null'] }, distance_mi: { type: ['integer', 'null'] }, page_url: { type: 'string' }, warnings: { type: 'array', items: { type: 'string' } } } },
        Updated: { type: 'object', properties: { status: { const: 'updated' }, id: { type: 'integer' }, page_url: { type: 'string' }, warnings: { type: 'array', items: { type: 'string' } }, event: ref('Event') } },
        Duplicate: { type: 'object', properties: { status: { const: 'duplicate' }, id: { type: 'integer', description: 'The event already listed.' }, message: { type: 'string' }, page_url: { type: 'string' } } },
        Held: { type: 'object', properties: { status: { const: 'held' }, id: { type: 'integer' }, message: { type: 'string' }, page_url: { type: 'string' }, event: ref('Event') } },
        Refused: { type: 'object', properties: { status: { enum: ['invalid', 'rejected'] }, error: { type: 'string' }, errors: { type: 'object', additionalProperties: { type: 'string' } } } },
      },
    },
  };
}
