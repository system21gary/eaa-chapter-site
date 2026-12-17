/**
 * Times typed as text: "7pm", "7:30 p", "0930", "19:30", "noon".
 *
 * One reader for both sides. The server imports parseTime() to read what was
 * submitted (src/lib/validate.js, f.time), and in the browser this file wires
 * up every <input data-time-field>, so the helper under the box accepts exactly
 * what the server will. Without JavaScript the box is a plain text field and
 * the server still reads it.
 *
 * A time with no am/pm is only taken as written when it cannot be misread: a
 * leading zero ("09:30") or an hour of 12 to 23 ("19:30"). "7" or "7:30" could
 * be morning or evening, so it asks rather than guess: a meeting typed as "7"
 * and filed at 7 in the morning is worse than a question.
 */

/**
 * Returns { ok: true, hh, mm, value: 'HH:MM', label: '7:30 PM' },
 * { ok: false, message } for something that is not a time yet, or
 * { ok: false, empty: true } for nothing at all.
 */
export function parseTime(raw) {
  const text = String(raw ?? '').trim().toLowerCase().replace(/\s+/g, ' ');
  if (!text) return { ok: false, empty: true };
  if (text === 'noon' || text === 'midday') return done(12, 0);
  if (text === 'midnight') return done(0, 0);

  const m = /^(\d{1,2})(?:[:.h ]?(\d{2}))?\s*(a|am|a\.m\.|p|pm|p\.m\.)?$/.exec(text) || /^(\d{1,2})(\d{2})\s*(a|am|p|pm)?$/.exec(text);
  if (!m) return { ok: false, message: 'Type a time like 7:30 pm, 9am or 19:30.' };
  let hh = Number(m[1]);
  const mm = m[2] === undefined ? 0 : Number(m[2]);
  const suffix = m[3] ? m[3][0] : null;
  if (mm > 59) return { ok: false, message: 'Minutes go up to 59.' };

  if (suffix) {
    if (hh < 1 || hh > 12) return { ok: false, message: 'With am or pm, the hour is 1 to 12.' };
    if (suffix === 'a') hh = hh === 12 ? 0 : hh;
    else hh = hh === 12 ? 12 : hh + 12;
    return done(hh, mm);
  }
  if (hh > 23) return { ok: false, message: 'Hours go up to 23.' };
  const leadingZero = /^0\d/.test(m[1]);
  if (hh >= 12 || hh === 0 || leadingZero) return done(hh, mm);
  const as = (h) => label(h, mm);
  return { ok: false, ambiguous: true, message: `Morning or evening? Add am or pm (${as(hh)} or ${as(hh + 12)}).` };
}

function label(hh, mm) {
  const h12 = hh % 12 === 0 ? 12 : hh % 12;
  return `${h12}:${String(mm).padStart(2, '0')} ${hh < 12 ? 'AM' : 'PM'}`;
}

function done(hh, mm) {
  return { ok: true, hh, mm, value: `${String(hh).padStart(2, '0')}:${String(mm).padStart(2, '0')}`, label: label(hh, mm) };
}

/** '19:30' -> '7:30 PM', for refilling a form. */
export function labelFor(value) {
  const m = /^(\d{2}):(\d{2})$/.exec(String(value ?? ''));
  return m ? label(Number(m[1]), Number(m[2])) : String(value ?? '');
}

/* --------------------------------------------------------------- browser */

if (typeof document !== 'undefined') {
  const wire = (input) => {
    const help = document.createElement('span');
    help.className = 'time-help';
    help.setAttribute('aria-live', 'polite');
    input.insertAdjacentElement('afterend', help);
    if (input.id) {
      help.id = `${input.id}-help`;
      input.setAttribute('aria-describedby', [input.getAttribute('aria-describedby'), help.id].filter(Boolean).join(' '));
    }
    const show = (finished) => {
      const r = parseTime(input.value);
      help.classList.remove('is-ok', 'is-bad');
      if (r.empty) {
        help.textContent = '';
        input.removeAttribute('aria-invalid');
        input.setCustomValidity('');
        return;
      }
      if (r.ok) {
        help.textContent = `✓ ${r.label}`;
        help.classList.add('is-ok');
        input.removeAttribute('aria-invalid');
        input.setCustomValidity('');
        if (finished) input.value = r.label; // tidy it once they move on
        return;
      }
      // While typing, a half-finished time ("7:3") is not an error yet.
      help.textContent = finished || r.ambiguous ? r.message : 'Keep typing…';
      help.classList.toggle('is-bad', Boolean(finished));
      if (finished) input.setAttribute('aria-invalid', 'true');
      input.setCustomValidity(finished ? r.message : '');
    };
    input.addEventListener('input', () => show(false));
    input.addEventListener('blur', () => show(true));
    if (input.value) show(true);
  };
  document.querySelectorAll('input[data-time-field]').forEach(wire);
}
