/* EAA Chapter 1699 — progressive enhancement only.
   Every page works with JavaScript disabled; this file adds polish.
   No inline handlers anywhere, which is what lets the CSP forbid them. */
(function () {
  'use strict';

  /* --------------------------------------------------------- mobile nav */
  var toggle = document.querySelector('.nav-toggle');
  var nav = document.getElementById('primary-nav');
  if (toggle && nav) {
    toggle.addEventListener('click', function () {
      var open = nav.classList.toggle('open');
      toggle.setAttribute('aria-expanded', String(open));
    });
  }

  /* ----------------------------------------------------------- carousel */
  document.querySelectorAll('[data-carousel]').forEach(function (root) {
    var track = root.querySelector('.carousel-track');
    var slides = root.querySelectorAll('.carousel-slide');
    var prev = root.querySelector('.carousel-prev');
    var next = root.querySelector('.carousel-next');
    var dots = root.querySelectorAll('.carousel-dots button');
    var counter = root.querySelector('.carousel-count .current');
    if (!track || slides.length < 2) return;

    var index = 0;

    function show(i) {
      index = Math.max(0, Math.min(i, slides.length - 1));
      track.style.transform = 'translateX(' + index * -100 + '%)';
      if (prev) prev.hidden = index === 0;
      if (next) next.hidden = index === slides.length - 1;
      dots.forEach(function (dot, d) {
        dot.setAttribute('aria-current', String(d === index));
      });
      slides.forEach(function (slide, s) {
        slide.setAttribute('aria-hidden', String(s !== index));
      });
      if (counter) counter.textContent = String(index + 1);
    }

    if (prev) prev.addEventListener('click', function () { show(index - 1); });
    if (next) next.addEventListener('click', function () { show(index + 1); });
    dots.forEach(function (dot, d) {
      dot.addEventListener('click', function () { show(d); });
    });

    root.addEventListener('keydown', function (e) {
      if (e.key === 'ArrowLeft') { show(index - 1); }
      if (e.key === 'ArrowRight') { show(index + 1); }
    });

    // Touch swipe.
    var startX = null;
    root.addEventListener('touchstart', function (e) { startX = e.touches[0].clientX; }, { passive: true });
    root.addEventListener('touchend', function (e) {
      if (startX === null) return;
      var dx = e.changedTouches[0].clientX - startX;
      if (Math.abs(dx) > 45) show(index + (dx < 0 ? 1 : -1));
      startX = null;
    });

    show(0);
  });

  /* ------------------------------------------- members bar "more" menu
     A <details> element, so it opens and closes without any script. This adds
     the usual dropdown manners: a click elsewhere or Esc closes it. The header
     is pinned, so on a short screen the menu scrolls itself: scrolling the
     page would never bring its last links into view. */
  var more = document.querySelector('.members-more');
  if (more) {
    var moreMenu = more.querySelector('.members-more-menu');
    var fitMore = function () {
      if (!more.open) return;
      var room = window.innerHeight - moreMenu.getBoundingClientRect().top - 8;
      moreMenu.style.maxHeight = Math.max(room, 120) + 'px';
      moreMenu.style.overflowY = 'auto';
    };
    more.addEventListener('toggle', fitMore);
    window.addEventListener('resize', fitMore);
    document.addEventListener('click', function (e) {
      if (more.open && !more.contains(e.target)) more.open = false;
    });
    more.addEventListener('keydown', function (e) {
      if (e.key === 'Escape' && more.open) {
        more.open = false;
        more.querySelector('summary').focus();
      }
    });
  }

  /* ------------------------------------------------- password strength UI
     Purely a hint for the member. The authoritative check runs on the
     server, which never trusts anything this function decides. */
  var pw = document.querySelector('[data-strength-for]');
  if (pw) {
    var bar = document.querySelector(pw.getAttribute('data-strength-for'));
    var label = document.querySelector('[data-strength-label]');
    pw.addEventListener('input', function () {
      var v = pw.value;
      var score = 0;
      if (v.length >= 12) score += 35;
      if (v.length >= 16) score += 20;
      if (v.length >= 20) score += 15;
      if (/[a-z]/.test(v) && /[A-Z]/.test(v)) score += 10;
      if (/\d/.test(v)) score += 8;
      if (/[^\w\s]/.test(v)) score += 8;
      if (new Set(v).size > 8) score += 10;
      score = Math.min(score, 100);

      if (bar) {
        bar.style.width = score + '%';
        bar.style.background = score < 40 ? '#b3261e' : score < 70 ? '#d98315' : '#1f7a4d';
      }
      if (label) {
        label.textContent = !v.length ? ''
          : score < 40 ? 'Too easy to guess'
          : score < 70 ? 'Getting there'
          : 'Strong — nice one';
      }
    });
  }

  /* ------------------------------------------------------ rich text editor
     Progressive enhancement. The server renders a plain <textarea> holding
     markdown; if Trix loaded, swap in the editor, seed it from the rendered
     HTML, and flip the format flag so the server converts the submission back
     to markdown. If Trix is missing or JS is off, the textarea is what gets
     submitted and nothing here runs. */
  document.querySelectorAll('[data-rich-editor]').forEach(function (field) {
    if (typeof window.Trix === 'undefined') return;

    var textarea = field.querySelector('[data-rich-source]');
    var initial = field.querySelector('[data-rich-initial]');
    var format = field.querySelector('[data-rich-format]');
    var hint = field.querySelector('[data-rich-hint]');
    if (!textarea || !format) return;

    // Trix needs an <input> to write into; the textarea keeps the field name
    // so whichever one is visible is the one that submits.
    var name = textarea.getAttribute('name');
    var hidden = document.createElement('input');
    hidden.type = 'hidden';
    hidden.id = name + '-trix-input';
    hidden.value = initial ? initial.innerHTML.trim() : '';

    var editor = document.createElement('trix-editor');
    editor.setAttribute('input', hidden.id);
    editor.setAttribute('class', 'trix-content');
    if (textarea.getAttribute('placeholder')) {
      editor.setAttribute('placeholder', textarea.getAttribute('placeholder'));
    }
    // Point the label at the editor so clicking it still focuses the field.
    var label = field.querySelector('label');
    if (label) label.removeAttribute('for');

    textarea.hidden = true;
    textarea.removeAttribute('required'); // a hidden required field blocks submit
    textarea.setAttribute('aria-hidden', 'true');
    textarea.tabIndex = -1;

    // A "Table" button. Trix cannot hold a real table, so this inserts a
    // starter table as markdown text, one row per line; the member edits the
    // cells as text and the page shows it as a table once saved.
    editor.addEventListener('trix-initialize', function () {
      var toolbar = editor.toolbarElement;
      var group = toolbar && toolbar.querySelector('.trix-button-group--block-tools');
      if (!group || group.querySelector('[data-insert-table]')) return;
      var btn = document.createElement('button');
      btn.type = 'button';
      btn.className = 'trix-button trix-button--text';
      btn.setAttribute('data-insert-table', '');
      btn.title = 'Insert a table';
      btn.textContent = 'Table';
      btn.addEventListener('click', function () {
        var ed = editor.editor;
        // A table row has to start its own line.
        var at = ed.getSelectedRange()[0];
        if (at > 0 && ed.getDocument().toString().charAt(at - 1) !== '\n') ed.insertLineBreak();
        var start = ed.getSelectedRange()[0];
        ed.insertHTML(
          '<div>| Heading | Heading |<br>| --- | --- |<br>| Cell | Cell |<br>| Cell | Cell |</div>'
        );
        editor.focus();
        // Select the first heading, ready to type over, rather than leaving
        // the cursor at the end of the last row.
        ed.setSelectedRange([start + 2, start + 9]);
      });
      group.appendChild(btn);
    });

    field.insertBefore(hidden, textarea);
    field.insertBefore(editor, textarea);
    field.classList.add('is-rich');
    if (hint) hint.hidden = false;

    // On submit, hand the editor's HTML over as the field's value and tell the
    // server what it is getting.
    var form = field.closest('form');
    if (form) {
      form.addEventListener('submit', function () {
        textarea.value = hidden.value;
        format.value = 'html';
      });
    }
  });

  /* --------------------------------------------- hero scroll cue */
  // A floating button that stays on screen and steps down the page one section
  // at a time. At the last section it turns around and goes back to the top.
  var cue = document.querySelector('[data-scroll-cue]');
  if (cue) {
    var sections = Array.prototype.slice.call(document.querySelectorAll('main > .hero, main > section'));
    var header = document.querySelector('.site-header');
    var reduce = window.matchMedia && window.matchMedia('(prefers-reduced-motion: reduce)').matches;
    var nextSection = function () {
      var headerH = header ? header.offsetHeight : 0;
      // At the very bottom there is nowhere further to go, even if a short
      // last section never reaches the top of the screen.
      if (window.scrollY + window.innerHeight >= document.documentElement.scrollHeight - 4) return null;
      for (var i = 0; i < sections.length; i++) {
        // "Next" is the first section whose top is still below the header.
        if (sections[i].getBoundingClientRect().top > headerH + 8) return sections[i];
      }
      return null;
    };
    var cueTimer = null;
    var refreshCue = function () {
      cueTimer = null;
      var up = !nextSection();
      cue.classList.toggle('is-up', up);
      cue.setAttribute('aria-label', up ? 'Back to the top' : 'Scroll down to see more');
    };
    var queueRefresh = function () { if (!cueTimer) cueTimer = window.requestAnimationFrame(refreshCue); };
    window.addEventListener('scroll', queueRefresh, { passive: true });
    window.addEventListener('resize', queueRefresh);
    cue.addEventListener('click', function (e) {
      e.preventDefault();
      var target = nextSection();
      var top = target
        ? window.scrollY + target.getBoundingClientRect().top - (header ? header.offsetHeight : 0)
        : 0;
      window.scrollTo({ top: Math.max(0, top), behavior: reduce ? 'auto' : 'smooth' });
    });
    refreshCue();
  }

  /* ------------------------------------------ phone number formatting */
  // Formats US numbers as you type: (518) 396-6775. A leading "+" means an
  // international number, which is left exactly as typed.
  document.querySelectorAll('input[type="tel"]').forEach(function (input) {
    function format() {
      var v = input.value;
      if (v.trim().charAt(0) === '+') return;
      var d = v.replace(/\D/g, '');
      if (d.length > 10 && d.charAt(0) === '1') d = d.slice(1);
      if (d.length > 10) return; // not a plain US number: leave it alone
      var out = d;
      if (d.length > 6) out = '(' + d.slice(0, 3) + ') ' + d.slice(3, 6) + '-' + d.slice(6);
      else if (d.length > 3) out = '(' + d.slice(0, 3) + ') ' + d.slice(3);
      else if (d.length > 0) out = d.length === 3 && v.length >= 3 ? '(' + d + ') ' : d;
      if (out !== v) input.value = out;
    }
    input.addEventListener('input', function (e) {
      // Let backspace delete cleanly instead of re-adding the punctuation.
      if (e.inputType && e.inputType.indexOf('delete') === 0) return;
      format();
    });
    input.addEventListener('blur', format);
  });

  /* ------------------------------------------------ time on page */
  // Reports how long this page was actually in front of the reader and how far
  // down they got, so the chapter can tell "read it" from "bounced". Counts only
  // time the tab is visible, sends a tiny summary (never the page's content, never
  // an identity) when the page is hidden or left, and does nothing at all if the
  // browser says "do not track". Bots do not run this, which keeps them out too.
  (function () {
    var meta = document.querySelector('meta[name="eaa-stats"]');
    if (!meta || !navigator.sendBeacon) return;
    if (navigator.doNotTrack === '1' || navigator.globalPrivacyControl) return;
    var base = meta.getAttribute('data-base') || '';
    var path = location.pathname;
    if (base && path.indexOf(base) === 0) path = path.slice(base.length) || '/';
    if (/^\/(members\/(admin|account)|login|logout|forgot|reset|invite)(\/|$)/.test(path)) return;

    var id = Math.random().toString(36).slice(2, 10);
    var visibleMs = 0;
    var shownAt = document.visibilityState === 'visible' ? Date.now() : null;
    var deepest = 0;
    function depth() {
      var d = document.documentElement;
      var room = d.scrollHeight - window.innerHeight;
      var pct = room <= 0 ? 100 : Math.round((window.scrollY / room) * 100);
      if (pct > deepest) deepest = Math.min(100, pct);
    }
    depth();
    window.addEventListener('scroll', depth, { passive: true });

    function report() {
      if (shownAt) { visibleMs += Date.now() - shownAt; shownAt = null; }
      var secs = Math.round(visibleMs / 1000);
      if (secs < 1) return;
      depth();
      navigator.sendBeacon(meta.getAttribute('content'), JSON.stringify({ i: id, p: path, t: secs, s: deepest }));
    }
    document.addEventListener('visibilitychange', function () {
      if (document.visibilityState === 'hidden') report();
      else shownAt = Date.now();
    });
    window.addEventListener('pagehide', report);
  })();

  /* ------------------------------------------- stats chart tooltips */
  // Hover (or tap) a column to read its number. The same figures are in the
  // "Show as a table" list under each chart, for keyboards and screen readers.
  var statTip = null;
  function showTip(target, x, y) {
    if (!statTip) {
      statTip = document.createElement('div');
      statTip.className = 'stat-tip';
      statTip.setAttribute('role', 'status');
      document.body.appendChild(statTip);
    }
    statTip.textContent = target.getAttribute('data-tip');
    statTip.hidden = false;
    var w = statTip.offsetWidth;
    statTip.style.left = Math.max(8, Math.min(x + 12, window.innerWidth - w - 8)) + 'px';
    statTip.style.top = Math.max(8, y - 38) + 'px';
  }
  document.addEventListener('mouseover', function (e) {
    var g = e.target.closest && e.target.closest('.stat-chart [data-tip]');
    if (g) showTip(g, e.clientX, e.clientY);
  });
  document.addEventListener('mousemove', function (e) {
    var g = e.target.closest && e.target.closest('.stat-chart [data-tip]');
    if (g && statTip && !statTip.hidden) showTip(g, e.clientX, e.clientY);
  });
  document.addEventListener('mouseout', function (e) {
    if (statTip && e.target.closest && e.target.closest('.stat-chart [data-tip]')) statTip.hidden = true;
  });
  document.addEventListener('click', function (e) {
    var g = e.target.closest && e.target.closest('.stat-chart [data-tip]');
    if (g) showTip(g, e.clientX, e.clientY);
    else if (statTip) statTip.hidden = true;
  });

  /* ------------------------------------------------------- tag picker */
  // Turns the plain comma-separated tags box into chips with type-ahead. It
  // suggests tags already in use (substring match, so "bui" finds both
  // "builders" and "homebuild") and still lets the writer make a new one. The
  // original input stays in the form, hidden, holding a comma-separated value,
  // so the server sees exactly what it always did.
  document.querySelectorAll('[data-tag-picker]').forEach(function (picker, pickerIndex) {
    var store = picker.querySelector('[data-tag-store]');
    if (!store) return;
    var known = [];
    try { known = JSON.parse(picker.getAttribute('data-known') || '[]'); } catch (e) { known = []; }
    var knownCount = {};
    known.forEach(function (k) { knownCount[k.tag] = k.n; });
    var max = parseInt(picker.getAttribute('data-max'), 10) || 8;

    function normalize(t) {
      return String(t || '').toLowerCase().replace(/[^a-z0-9-]/g, '').replace(/^-+|-+$/g, '').slice(0, 40);
    }

    var tags = [];
    store.value.split(',').forEach(function (t) {
      t = normalize(t);
      if (t && tags.indexOf(t) < 0 && tags.length < max) tags.push(t);
    });

    // Build the interface.
    var listId = 'tag-list-' + pickerIndex;
    var box = document.createElement('div');
    box.className = 'tag-box';
    var entry = document.createElement('input');
    entry.type = 'text';
    entry.className = 'tag-entry';
    entry.id = 'tags-input';
    entry.setAttribute('autocomplete', 'off');
    entry.setAttribute('autocapitalize', 'off');
    entry.setAttribute('spellcheck', 'false');
    entry.setAttribute('role', 'combobox');
    entry.setAttribute('aria-autocomplete', 'list');
    entry.setAttribute('aria-expanded', 'false');
    entry.setAttribute('aria-controls', listId);
    entry.setAttribute('maxlength', '40');
    var list = document.createElement('ul');
    list.className = 'tag-list';
    list.id = listId;
    list.setAttribute('role', 'listbox');
    list.hidden = true;
    var status = document.createElement('div');
    status.className = 'sr-only';
    status.setAttribute('aria-live', 'polite');
    box.appendChild(entry);
    picker.appendChild(box);
    picker.appendChild(list);
    picker.appendChild(status);
    store.type = 'hidden';

    var rows = []; // what the dropdown is showing: { tag, isNew }
    var active = 0;

    function say(msg) { status.textContent = msg; }

    function sync() {
      store.value = tags.join(', ');
      box.querySelectorAll('.tag-chip').forEach(function (c) { c.remove(); });
      tags.forEach(function (t) {
        var chip = document.createElement('span');
        var isNew = !(t in knownCount);
        chip.className = 'tag-chip' + (isNew ? ' is-new' : '');
        chip.appendChild(document.createTextNode(t));
        if (isNew) {
          var badge = document.createElement('span');
          badge.className = 'tag-new';
          badge.textContent = 'new';
          chip.appendChild(badge);
        }
        var x = document.createElement('button');
        x.type = 'button';
        x.setAttribute('aria-label', 'Remove tag ' + t);
        x.textContent = '×';
        x.addEventListener('click', function () { removeTag(t); entry.focus(); });
        chip.appendChild(x);
        box.insertBefore(chip, entry);
      });
      var full = tags.length >= max;
      entry.disabled = full;
      entry.placeholder = full ? 'Tag limit reached' : (tags.length ? '' : 'meeting-notes, young-eagles, safety');
    }

    function addTag(raw) {
      var t = normalize(raw);
      if (!t) return false;
      if (tags.indexOf(t) >= 0) { say(t + ' is already added'); return false; }
      if (tags.length >= max) { say('You can add up to ' + max + ' tags'); return false; }
      tags.push(t);
      sync();
      say(t in knownCount ? 'Added existing tag ' + t : 'Added new tag ' + t);
      return true;
    }

    function removeTag(t) {
      tags = tags.filter(function (x) { return x !== t; });
      sync();
      say('Removed tag ' + t);
    }

    function matchesFor(q) {
      if (!q) return [];
      return known
        .filter(function (k) { return tags.indexOf(k.tag) < 0 && k.tag.indexOf(q) >= 0; })
        .sort(function (a, b) {
          var ap = a.tag.indexOf(q) === 0 ? 0 : 1;
          var bp = b.tag.indexOf(q) === 0 ? 0 : 1;
          return ap - bp || b.n - a.n || (a.tag < b.tag ? -1 : 1);
        })
        .slice(0, 6);
    }

    function closeList() {
      list.hidden = true;
      entry.setAttribute('aria-expanded', 'false');
      entry.removeAttribute('aria-activedescendant');
      rows = [];
    }

    function renderList() {
      var q = normalize(entry.value);
      list.textContent = '';
      rows = [];
      if (!q || entry.disabled) { closeList(); return; }
      matchesFor(q).forEach(function (k) { rows.push({ tag: k.tag, isNew: false, n: k.n }); });
      if (!(q in knownCount) && tags.indexOf(q) < 0) rows.push({ tag: q, isNew: true });
      if (!rows.length) { closeList(); return; }
      if (active >= rows.length) active = 0;
      rows.forEach(function (r, i) {
        var li = document.createElement('li');
        li.id = listId + '-' + i;
        li.setAttribute('role', 'option');
        li.setAttribute('aria-selected', String(i === active));
        li.className = 'tag-option' + (i === active ? ' is-active' : '') + (r.isNew ? ' is-create' : '');
        // The name is one element so the row's flex gap never splits the word.
        var name = document.createElement('span');
        name.className = 'tag-name';
        li.appendChild(name);
        if (r.isNew) {
          name.appendChild(document.createTextNode('Create new tag “' + r.tag + '”'));
        } else {
          var at = r.tag.indexOf(q);
          name.appendChild(document.createTextNode(r.tag.slice(0, at)));
          var b = document.createElement('strong');
          b.textContent = r.tag.slice(at, at + q.length);
          name.appendChild(b);
          name.appendChild(document.createTextNode(r.tag.slice(at + q.length)));
          var used = document.createElement('span');
          used.className = 'tag-used';
          used.textContent = r.n === 1 ? 'used once' : 'used ' + r.n + ' times';
          li.appendChild(used);
        }
        // mousedown, not click, so the field keeps focus.
        li.addEventListener('mousedown', function (e) {
          e.preventDefault();
          choose(i);
        });
        list.appendChild(li);
      });
      list.hidden = false;
      entry.setAttribute('aria-expanded', 'true');
      entry.setAttribute('aria-activedescendant', listId + '-' + active);
    }

    function choose(i) {
      var r = rows[i];
      if (!r) return false;
      var ok = addTag(r.tag);
      entry.value = '';
      active = 0;
      closeList();
      return ok;
    }

    entry.addEventListener('input', function () {
      // Pasted or typed separators finish the tags before them.
      if (/[\s,]/.test(entry.value)) {
        var parts = entry.value.split(/[\s,]+/);
        var rest = parts.pop();
        parts.forEach(addTag);
        entry.value = rest;
      }
      active = 0;
      renderList();
    });

    entry.addEventListener('keydown', function (e) {
      var hasText = normalize(entry.value) !== '';
      if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
        if (!rows.length) { renderList(); if (!rows.length) return; }
        e.preventDefault();
        active = (active + (e.key === 'ArrowDown' ? 1 : -1) + rows.length) % rows.length;
        renderList();
      } else if (e.key === 'Enter') {
        if (rows.length) { e.preventDefault(); choose(active); }
        else if (hasText) { e.preventDefault(); addTag(entry.value); entry.value = ''; }
        // Empty field: let Enter submit the form as usual.
      } else if (e.key === 'Tab' && !e.shiftKey && hasText) {
        e.preventDefault();
        if (rows.length) choose(active);
        else { addTag(entry.value); entry.value = ''; closeList(); }
      } else if (e.key === ' ' || e.key === ',') {
        e.preventDefault();
        if (hasText) { addTag(entry.value); entry.value = ''; active = 0; closeList(); }
      } else if (e.key === 'Backspace' && !entry.value && tags.length) {
        removeTag(tags[tags.length - 1]);
      } else if (e.key === 'Escape') {
        closeList();
      }
    });

    entry.addEventListener('blur', function () { closeList(); });
    box.addEventListener('click', function (e) { if (e.target === box) entry.focus(); });

    // Anything typed but not yet added still counts when the form is sent.
    var form = store.closest('form');
    if (form) {
      form.addEventListener('submit', function () {
        if (normalize(entry.value)) { addTag(entry.value); entry.value = ''; }
      });
    }

    sync();
  });

  /* ------------------------------------------ inline suggestions */
  // For ordinary text boxes that tend to repeat ("Hangar 6", "DeWalt"). Shows
  // values already in use as you type, but never forces a choice: nothing is
  // pre-selected, so Enter and Tab behave as normal unless you have deliberately
  // moved onto a suggestion with the arrow keys or the mouse. Keep typing and
  // your own text stands.
  document.querySelectorAll('input[data-suggest]').forEach(function (input, index) {
    var values = [];
    try { values = JSON.parse(input.getAttribute('data-suggest') || '[]'); } catch (e) { values = []; }
    if (!values.length) return;

    var wrap = document.createElement('div');
    wrap.className = 'suggest-wrap';
    input.parentNode.insertBefore(wrap, input);
    wrap.appendChild(input);
    var listId = 'suggest-list-' + index;
    var list = document.createElement('ul');
    list.className = 'tag-list suggest-list';
    list.id = listId;
    list.setAttribute('role', 'listbox');
    list.hidden = true;
    wrap.appendChild(list);
    input.setAttribute('role', 'combobox');
    input.setAttribute('aria-autocomplete', 'list');
    input.setAttribute('aria-expanded', 'false');
    input.setAttribute('aria-controls', listId);

    var shown = [];
    var active = -1; // -1: nothing chosen, so keys behave normally

    function close() {
      list.hidden = true;
      active = -1;
      shown = [];
      input.setAttribute('aria-expanded', 'false');
      input.removeAttribute('aria-activedescendant');
    }

    function render() {
      var q = input.value.trim().toLowerCase();
      list.textContent = '';
      if (!q) { close(); return; }
      shown = values
        .filter(function (v) { var l = v.toLowerCase(); return l.indexOf(q) >= 0 && l !== q; })
        .sort(function (a, b) {
          var ap = a.toLowerCase().indexOf(q) === 0 ? 0 : 1;
          var bp = b.toLowerCase().indexOf(q) === 0 ? 0 : 1;
          return ap - bp;
        })
        .slice(0, 6);
      if (!shown.length) { close(); return; }
      var head = document.createElement('li');
      head.className = 'suggest-head';
      head.setAttribute('role', 'presentation');
      head.textContent = 'Already used — or keep typing your own';
      list.appendChild(head);
      shown.forEach(function (v, i) {
        var li = document.createElement('li');
        li.id = listId + '-' + i;
        li.setAttribute('role', 'option');
        li.setAttribute('aria-selected', String(i === active));
        li.className = 'tag-option' + (i === active ? ' is-active' : '');
        var at = v.toLowerCase().indexOf(q);
        var name = document.createElement('span');
        name.className = 'tag-name';
        name.appendChild(document.createTextNode(v.slice(0, at)));
        var b = document.createElement('strong');
        b.textContent = v.slice(at, at + q.length);
        name.appendChild(b);
        name.appendChild(document.createTextNode(v.slice(at + q.length)));
        li.appendChild(name);
        li.addEventListener('mousedown', function (e) { e.preventDefault(); pick(i); });
        list.appendChild(li);
      });
      list.hidden = false;
      input.setAttribute('aria-expanded', 'true');
      if (active >= 0) input.setAttribute('aria-activedescendant', listId + '-' + active);
      else input.removeAttribute('aria-activedescendant');
    }

    function pick(i) {
      if (shown[i] === undefined) return;
      input.value = shown[i];
      close();
      input.dispatchEvent(new Event('input', { bubbles: true }));
    }

    input.addEventListener('input', function () { active = -1; render(); });
    input.addEventListener('keydown', function (e) {
      if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
        if (!shown.length) { render(); if (!shown.length) return; }
        e.preventDefault();
        var step = e.key === 'ArrowDown' ? 1 : -1;
        // From "nothing chosen" the first press lands on the first/last suggestion.
        active = active < 0 ? (step > 0 ? 0 : shown.length - 1) : active + step;
        if (active < 0 || active >= shown.length) active = -1; // wrap back to "just my text"
        render();
      } else if ((e.key === 'Enter' || e.key === 'Tab') && active >= 0 && !list.hidden) {
        e.preventDefault();
        pick(active);
      } else if (e.key === 'Escape') {
        close();
      }
    });
    input.addEventListener('blur', close);
  });

  /* --------------------------- cards / compact panel toggle (events) */
  // Two server-rendered versions of the same list; this shows one and remembers
  // the choice. Without JavaScript the cards show and the toggle stays hidden.
  var panelToggle = document.querySelector('[data-panel-toggle]');
  if (panelToggle) {
    var panels = document.querySelectorAll('[data-panel]');
    var panelKey = panelToggle.getAttribute('data-key');
    var showPanel = function (view) {
      panels.forEach(function (p) { p.hidden = p.getAttribute('data-panel') !== view; });
      panelToggle.querySelectorAll('[data-view]').forEach(function (b) {
        b.setAttribute('aria-pressed', String(b.getAttribute('data-view') === view));
      });
    };
    var savedPanel = null;
    try { savedPanel = window.localStorage.getItem(panelKey); } catch (e) { /* storage blocked: still works */ }
    showPanel(savedPanel === 'compact' ? 'compact' : 'cards');
    panelToggle.hidden = false;
    panelToggle.addEventListener('click', function (e) {
      var btn = e.target.closest('[data-view]');
      if (!btn) return;
      var view = btn.getAttribute('data-view');
      showPanel(view);
      try { window.localStorage.setItem(panelKey, view); } catch (err) { /* see above */ }
    });
  }

  /* ------------------------------------- cards / compact layout toggle */
  var viewToggle = document.querySelector('[data-view-toggle]');
  var viewTarget = document.querySelector('[data-view-target]');
  if (viewToggle && viewTarget) {
    // Each page remembers its own choice; the Tool Locker's key predates the attribute.
    var KEY = viewToggle.getAttribute('data-view-key') || 'eaa1699.locker.view';
    var setView = function (view) {
      viewTarget.classList.toggle('is-compact', view === 'compact');
      viewToggle.querySelectorAll('[data-view]').forEach(function (b) {
        b.setAttribute('aria-pressed', String(b.getAttribute('data-view') === view));
      });
    };
    var saved = null;
    try { saved = window.localStorage.getItem(KEY); } catch (e) { /* storage blocked: still works, just not remembered */ }
    setView(saved === 'compact' ? 'compact' : 'cards');
    viewToggle.hidden = false;
    viewToggle.addEventListener('click', function (e) {
      var btn = e.target.closest('[data-view]');
      if (!btn) return;
      var view = btn.getAttribute('data-view');
      setView(view);
      try { window.localStorage.setItem(KEY, view); } catch (err) { /* see above */ }
    });
  }

  /* ------------------------------------------ filter a list as you type */
  // Used by the member directory and Admin → People. Matches every word typed,
  // in any order, against each item's data-filter-text. Optional dropdowns in
  // the box (<select data-filter-select="role">) narrow it further: an item
  // matches when its data-filter-role attribute (space-separated tokens)
  // contains the chosen value; the empty option means "any".
  var filterBox = document.querySelector('[data-filter]');
  var filterList = document.querySelector('[data-filter-list]');
  if (filterBox && filterList) {
    var filterInput = filterBox.querySelector('[data-filter-input]');
    var filterCount = filterBox.querySelector('[data-filter-count]');
    var filterEmpty = document.querySelector('[data-filter-empty]');
    var filterClear = filterBox.querySelector('[data-filter-clear]');
    var filterSelects = Array.prototype.slice.call(filterBox.querySelectorAll('select[data-filter-select]'));
    var filterItems = Array.prototype.slice.call(filterList.querySelectorAll('[data-filter-item]'));
    var applyFilter = function () {
      var words = filterInput.value.toLowerCase().split(/\s+/).filter(Boolean);
      var picks = filterSelects
        .filter(function (sel) { return sel.value; })
        .map(function (sel) { return { key: 'data-filter-' + sel.getAttribute('data-filter-select'), value: sel.value }; });
      var shown = 0;
      filterItems.forEach(function (item) {
        var text = item.getAttribute('data-filter-text') || '';
        var match = words.every(function (w) { return text.indexOf(w) !== -1; }) &&
          picks.every(function (p) { return (' ' + (item.getAttribute(p.key) || '') + ' ').indexOf(' ' + p.value + ' ') !== -1; });
        item.hidden = !match;
        if (match) shown += 1;
      });
      var active = words.length > 0 || picks.length > 0;
      filterCount.textContent = active ? shown + ' of ' + filterItems.length : '';
      if (filterClear) filterClear.hidden = !active;
      if (filterEmpty) filterEmpty.hidden = shown !== 0;
    };
    // data-filter-remember: keep the search for this tab, so a page reload (a
    // role change, a suspension) does not lose it. Escape clears the text.
    var rememberKey = filterBox.hasAttribute('data-filter-remember') ? 'eaa1699.filter.' + location.pathname : null;
    var remember = function () {
      if (!rememberKey) return;
      var state = { q: filterInput.value };
      filterSelects.forEach(function (sel) { state[sel.getAttribute('data-filter-select')] = sel.value; });
      var any = Object.keys(state).some(function (k) { return state[k]; });
      try {
        if (any) sessionStorage.setItem(rememberKey, JSON.stringify(state));
        else sessionStorage.removeItem(rememberKey);
      } catch (e) { /* storage blocked: the filter still works, it is just not kept */ }
    };
    if (rememberKey) {
      try {
        var saved = JSON.parse(sessionStorage.getItem(rememberKey) || 'null');
        if (saved && typeof saved === 'object') {
          if (!filterInput.value && typeof saved.q === 'string') filterInput.value = saved.q;
          filterSelects.forEach(function (sel) {
            var v = saved[sel.getAttribute('data-filter-select')];
            // Only a value the dropdown still offers.
            if (typeof v === 'string' && Array.prototype.some.call(sel.options, function (o) { return o.value === v; })) sel.value = v;
          });
        }
      } catch (e) { /* unreadable or blocked: start empty */ }
    }
    var refilter = function () { applyFilter(); remember(); };
    filterBox.hidden = false;
    filterInput.addEventListener('input', refilter);
    filterSelects.forEach(function (sel) { sel.addEventListener('change', refilter); });
    filterInput.addEventListener('keydown', function (e) {
      if (e.key === 'Escape' && filterInput.value) {
        e.preventDefault();
        filterInput.value = '';
        refilter();
      }
    });
    if (filterClear) {
      filterClear.addEventListener('click', function () {
        filterInput.value = '';
        filterSelects.forEach(function (sel) { sel.value = ''; });
        refilter();
        filterInput.focus();
      });
    }
    applyFilter();
  }

  /* --------------------------------------------------- copy to clipboard
     <button data-copy="#id" hidden> copies that field's text. Hidden until this
     runs, so it never shows where it cannot work. */
  document.querySelectorAll('button[data-copy]').forEach(function (btn) {
    var source = document.querySelector(btn.getAttribute('data-copy'));
    if (!source || !navigator.clipboard) return;
    var status = btn.parentElement && btn.parentElement.querySelector('[data-copy-status]');
    btn.hidden = false;
    btn.addEventListener('click', function () {
      navigator.clipboard.writeText(source.value || source.textContent || '').then(function () {
        if (status) status.textContent = 'Copied. Paste it into your assistant.';
      }, function () {
        source.focus();
        if (source.select) source.select();
        if (status) status.textContent = 'Could not copy: it is selected, press Ctrl+C.';
      });
    });
  });

  /* ------------------------------------------- confirm destructive actions */
  document.querySelectorAll('form[data-confirm]').forEach(function (form) {
    form.addEventListener('submit', function (e) {
      if (!window.confirm(form.getAttribute('data-confirm'))) e.preventDefault();
    });
  });

  /* ------------------------------------------------ drag-and-drop file picker
     Wraps a file input marked data-dropzone. The native "Choose file" button
     stays, so keyboards, screen readers and browsers without drag-and-drop
     work as before; dropping a file on the box just fills that same input. */
  var pageDropZone = null;
  document.querySelectorAll('input[type="file"][data-dropzone]').forEach(function (input) {
    var maxBytes = Number(input.getAttribute('data-max-bytes')) || 0;
    var zone = document.createElement('div');
    zone.className = 'dropzone';
    var prompt = document.createElement('p');
    prompt.className = 'dropzone-prompt';
    var multiple = input.multiple;
    var maxFiles = Number(input.getAttribute('data-max-files')) || 0;
    prompt.textContent = multiple ? 'Drag photos here, or choose some:' : 'Drag a file here, or choose one:';
    var status = document.createElement('p');
    status.className = 'dropzone-status';
    status.setAttribute('aria-live', 'polite');
    input.parentNode.insertBefore(zone, input);
    zone.appendChild(prompt);
    zone.appendChild(input);
    zone.appendChild(status);

    function size(n) {
      if (n < 1024) return n + ' B';
      if (n < 1048576) return Math.round(n / 1024) + ' KB';
      return (n / 1048576).toFixed(1) + ' MB';
    }
    function show(message, bad) {
      status.textContent = message;
      status.classList.toggle('is-bad', Boolean(bad));
    }
    function check() {
      var file = input.files && input.files[0];
      if (!file) { show(''); return; }
      if (maxBytes && file.size > maxBytes) {
        input.value = '';
        show(file.name + ' is ' + size(file.size) + ', over the ' + size(maxBytes) + ' limit.', true);
        return;
      }
      show('Ready: ' + file.name + ' (' + size(file.size) + ')');
    }
    input.addEventListener('change', check);

    // Several files at once (data-dropzone on an input with `multiple`).
    // Files over the size limit, or past the file-count limit, are dropped from
    // the selection with a message; the rest are kept. A drop adds to what is
    // already chosen instead of replacing it.
    var applying = false;
    function setFiles(list) {
      var kept = [];
      var big = 0;
      var extra = 0;
      list.forEach(function (file) {
        if (maxBytes && file.size > maxBytes) { big += 1; return; }
        if (maxFiles && kept.length >= maxFiles) { extra += 1; return; }
        kept.push(file);
      });
      var transfer = new DataTransfer();
      kept.forEach(function (file) { transfer.items.add(file); });
      applying = true;
      input.files = transfer.files;
      input.dispatchEvent(new Event('change')); // let the preview thumbnails refresh
      applying = false;
      var notes = [];
      if (big) notes.push(big + ' over the ' + size(maxBytes) + ' limit');
      if (extra) notes.push(extra + ' past the limit of ' + maxFiles);
      var total = kept.reduce(function (n, file) { return n + file.size; }, 0);
      var ready = kept.length
        ? kept.length + ' photo' + (kept.length === 1 ? '' : 's') + ' ready (' + size(total) + ')'
        : '';
      show([ready, notes.length ? 'not added: ' + notes.join(', ') : ''].filter(Boolean).join('. '), notes.length > 0);
    }
    if (multiple) {
      input.removeEventListener('change', check);
      input.addEventListener('change', function () {
        if (!applying) setFiles(Array.prototype.slice.call(input.files || []));
      });
    }

    // Adds dropped image files to what is already chosen. Returns how many were new.
    function addDropped(files) {
      var have = Array.prototype.slice.call(input.files || []);
      var seen = {};
      have.forEach(function (f) { seen[f.name + '|' + f.size + '|' + f.lastModified] = true; });
      var fresh = 0;
      Array.prototype.slice.call(files).forEach(function (f) {
        if (!/^image\//.test(f.type)) return;
        var key = f.name + '|' + f.size + '|' + f.lastModified;
        if (!seen[key]) { seen[key] = true; have.push(f); fresh += 1; }
      });
      try { setFiles(have); } catch (err) {
        show('Your browser could not take those files. Use Choose files instead.', true);
        return 0;
      }
      return fresh;
    }
    if (multiple && !pageDropZone) pageDropZone = { zone: zone, add: addDropped, status: status };

    ['dragenter', 'dragover'].forEach(function (name) {
      zone.addEventListener(name, function (e) {
        e.preventDefault();
        zone.classList.add('is-over');
      });
    });
    zone.addEventListener('dragleave', function (e) {
      if (!zone.contains(e.relatedTarget)) zone.classList.remove('is-over');
    });
    zone.addEventListener('drop', function (e) {
      e.preventDefault();
      zone.classList.remove('is-over');
      var files = e.dataTransfer && e.dataTransfer.files;
      if (!files || !files.length) return;
      if (multiple) { addDropped(files); return; }
      if (/^image\//.test(input.accept || '') && !/^image\//.test(files[0].type)) {
        show(files[0].name + ' is not an image.', true);
        return;
      }
      try {
        var transfer = new DataTransfer();
        transfer.items.add(files[0]);
        input.files = transfer.files;
      } catch (err) {
        show('Your browser could not take that file. Use Choose file instead.', true);
        return;
      }
      check();
      input.dispatchEvent(new Event('change')); // refreshes any preview thumbnail
      if (files.length > 1 && input.files.length) {
        show('One file at a time: using ' + files[0].name + '. Add the others separately.', true);
      }
    });
  });

  /* A page with a multi-photo drop zone takes image files dropped ANYWHERE on it.
     Otherwise a drop that misses the box either makes the browser open the file
     in place of the form, or lands in the rich-text editor, which accepts it as
     an attachment and focuses itself, scrolling the page back up to the editor.
     These listeners run first (capture) so nothing else sees a file drag. The
     page is never scrolled: a toast confirms what was added. */
  if (pageDropZone) {
    var isFileDrag = function (e) {
      var types = e.dataTransfer && e.dataTransfer.types;
      return Boolean(types) && Array.prototype.indexOf.call(types, 'Files') !== -1;
    };
    // A drag over a different drop zone (the cover image box) is that box's own.
    var otherZone = function (e) {
      var z = e.target && e.target.closest && e.target.closest('.dropzone');
      return Boolean(z) && z !== pageDropZone.zone;
    };
    var overCount = 0;
    ['dragenter', 'dragover'].forEach(function (name) {
      document.addEventListener(name, function (e) {
        if (!isFileDrag(e) || otherZone(e)) return;
        e.preventDefault();
        e.stopPropagation();
        if (name === 'dragenter') overCount += 1;
        pageDropZone.zone.classList.add('is-over');
      }, true);
    });
    document.addEventListener('dragleave', function (e) {
      if (!isFileDrag(e) || otherZone(e)) return;
      overCount = Math.max(0, overCount - 1);
      if (overCount === 0) pageDropZone.zone.classList.remove('is-over');
    }, true);
    document.addEventListener('drop', function (e) {
      if (!isFileDrag(e) || otherZone(e)) return;
      e.preventDefault();
      e.stopPropagation();
      overCount = 0;
      pageDropZone.zone.classList.remove('is-over');
      var files = e.dataTransfer.files;
      if (!files || !files.length) return;
      var y = window.scrollY;
      var added = pageDropZone.add(files);
      window.scrollTo(0, y); // whatever just happened, stay where you are
      showToast(
        added ? added + ' photo' + (added === 1 ? '' : 's') + ' added. They upload when you save the post.'
              : 'No new images to add. Only image files can be dropped here.',
        added ? 'success' : 'info'
      );
    }, true);
  }

  /* ------------------------------------------------------ photo tiles
     The photos on a blog post's edit page. Every action happens at once, in the
     background (no waiting for Save): dragging a tile saves the new order, and
     Make cover / Delete ask first, then do it and update the page. */
  document.querySelectorAll('[data-photo-sorter]').forEach(function (list) {
    var csrf = list.getAttribute('data-csrf');
    var orderUrl = list.getAttribute('data-order-url');
    var dragging = null;
    var orderBefore = '';

    function ids() {
      return Array.prototype.map.call(list.children, function (tile) { return tile.getAttribute('data-id'); });
    }
    function post(url, body) {
      return window.fetch(url, {
        method: 'POST',
        credentials: 'same-origin',
        headers: {
          'X-CSRF-Token': csrf,
          Accept: 'application/json',
          'Content-Type': 'application/x-www-form-urlencoded'
        },
        body: body || ''
      }).then(function (res) {
        return res.json().then(
          function (data) { return { ok: res.ok && data.ok, data: data }; },
          function () { return { ok: false, data: { message: 'That did not save. Reload the page and try again.' } }; }
        );
      });
    }
    function done(result, fallback) {
      showToast(result.data.message || fallback, result.ok ? 'success' : 'error');
    }
    function setCoverImage(src) {
      var holder = document.getElementById('cover-current');
      if (!holder) return;
      if (src) holder.querySelector('img').src = src;
      holder.classList.toggle('has-cover', Boolean(src));
    }
    Array.prototype.forEach.call(list.children, function (tile) { tile.draggable = true; });

    list.addEventListener('click', function (e) {
      var btn = e.target.closest && e.target.closest('button[data-photo-cover], button[data-photo-delete]');
      if (!btn) return;
      var tile = btn.closest('.photo-tile');
      var isCover = btn.hasAttribute('data-photo-cover');
      var question = isCover
        ? 'Make this photo the cover image of the post?'
        : (tile.classList.contains('is-cover')
          ? 'Delete this photo? It is the cover image, so the post will have no cover.'
          : 'Delete this photo from the post?');
      if (!window.confirm(question)) return;
      tile.classList.add('is-busy');
      post(tile.getAttribute(isCover ? 'data-cover-url' : 'data-delete-url')).then(function (result) {
        tile.classList.remove('is-busy');
        done(result, 'That did not save.');
        if (!result.ok) return;
        if (isCover) {
          Array.prototype.forEach.call(list.children, function (t) {
            t.classList.toggle('is-cover', t === tile);
            t.querySelector('[data-photo-cover]').disabled = t === tile;
          });
          setCoverImage(tile.getAttribute('data-full-src'));
        } else {
          if (result.data.coverCleared) setCoverImage(null);
          tile.remove();
        }
      }).catch(function () {
        tile.classList.remove('is-busy');
        showToast('Could not reach the site. Check your connection and try again.', 'error');
      });
    });

    list.addEventListener('dragstart', function (e) {
      var tile = e.target.closest && e.target.closest('.photo-tile');
      if (!tile) return;
      dragging = tile;
      orderBefore = ids().join(',');
      tile.classList.add('is-dragging');
      e.dataTransfer.effectAllowed = 'move';
      e.dataTransfer.setData('application/x-photo-tile', tile.getAttribute('data-id')); // Firefox needs data to start a drag
    });
    list.addEventListener('dragend', function () {
      if (!dragging) return;
      dragging.classList.remove('is-dragging');
      dragging = null;
      var now = ids().join(',');
      if (now === orderBefore) return;
      post(orderUrl, 'order=' + encodeURIComponent(now)).then(function (result) {
        done(result, 'Order saved.');
      }).catch(function () {
        showToast('Could not reach the site. The new order was not saved.', 'error');
      });
    });
    list.addEventListener('dragover', function (e) {
      if (!dragging) return;
      e.preventDefault();
      var over = e.target.closest && e.target.closest('.photo-tile');
      if (!over || over === dragging) return;
      var box = over.getBoundingClientRect();
      var after = (e.clientX - box.left) > box.width / 2;
      list.insertBefore(dragging, after ? over.nextElementSibling : over);
    });
    list.addEventListener('drop', function (e) { if (dragging) e.preventDefault(); });
  });

  /* A button that asks first (for forms with more than one button, where the form itself cannot). */
  document.querySelectorAll('[data-confirm-button]').forEach(function (button) {
    button.addEventListener('click', function (e) {
      if (!window.confirm(button.getAttribute('data-confirm-button'))) e.preventDefault();
    });
  });

  /* ----------------------------------------------- spam trap timestamp */
  document.querySelectorAll('input[name="rendered_at"]').forEach(function (input) {
    input.value = String(Date.now());
  });

  /* ------------------------------------------- image upload previews */
  document.querySelectorAll('input[type="file"][data-preview]').forEach(function (input) {
    var target = document.querySelector(input.getAttribute('data-preview'));
    if (!target) return;
    input.addEventListener('change', function () {
      target.innerHTML = '';
      Array.prototype.slice.call(input.files || []).forEach(function (file) {
        if (!/^image\//.test(file.type)) return;
        var img = document.createElement('img');
        img.src = URL.createObjectURL(file);
        img.alt = '';
        img.addEventListener('load', function () { URL.revokeObjectURL(img.src); });
        var wrap = document.createElement('div');
        wrap.className = 'preview-thumb';
        wrap.appendChild(img);
        target.appendChild(wrap);
      });
    });
  });

  /* --------------------------------------------------------- toasts */
  // Short messages that float over the page and fade by themselves, so saving
  // something never shoves the page around. Success and info fade quickly; an
  // error stays longer so it is not missed, and any toast can be closed.
  var toastHost = null;
  function showToast(message, type) {
    type = type || 'success';
    if (!toastHost) {
      toastHost = document.createElement('div');
      toastHost.className = 'toasts';
      toastHost.setAttribute('role', 'status');
      toastHost.setAttribute('aria-live', 'polite');
      document.body.appendChild(toastHost);
    }
    var toast = document.createElement('div');
    toast.className = 'toast flash flash-' + type;
    var icon = document.createElement('span');
    icon.className = 'flash-icon';
    icon.setAttribute('aria-hidden', 'true');
    icon.textContent = type === 'success' ? '✓' : type === 'error' ? '!' : 'i';
    var text = document.createElement('p');
    text.textContent = message;
    var close = document.createElement('button');
    close.type = 'button';
    close.className = 'toast-close';
    close.setAttribute('aria-label', 'Dismiss');
    close.textContent = '×';
    toast.appendChild(icon);
    toast.appendChild(text);
    toast.appendChild(close);
    toastHost.appendChild(toast);

    var timer = null;
    function leave() {
      window.clearTimeout(timer);
      toast.classList.add('is-leaving');
      window.setTimeout(function () { toast.remove(); }, 400);
    }
    close.addEventListener('click', leave);
    timer = window.setTimeout(leave, type === 'error' ? 9000 : 4000);
    return toast;
  }

  // Messages the server put at the top of the page become toasts too.
  document.querySelectorAll('main .flash').forEach(function (flash) {
    var p = flash.querySelector('p');
    var type = (flash.className.match(/flash-(success|error|info)/) || [])[1] || 'info';
    if (p) showToast(p.textContent, type);
    var holder = flash.parentNode;
    (holder && holder.classList.contains('wrap') ? holder : flash).remove();
  });

  /* ------------------------------------------ keep your place on reload */
  // A form that has to reload the page (a role change, suspend) remembers how
  // far down you were and puts you back there, instead of jumping to the top.
  var SCROLL_KEY = 'eaa.scroll';
  function rememberScroll() {
    try { window.sessionStorage.setItem(SCROLL_KEY, JSON.stringify({ p: location.pathname, y: window.scrollY })); } catch (e) { /* ignore */ }
  }
  try {
    var kept = JSON.parse(window.sessionStorage.getItem(SCROLL_KEY) || 'null');
    window.sessionStorage.removeItem(SCROLL_KEY);
    if (kept && kept.p === location.pathname && kept.y > 0) window.scrollTo(0, kept.y);
  } catch (e) { /* ignore */ }
  document.addEventListener('submit', function (e) {
    if (e.target.hasAttribute && e.target.hasAttribute('data-keep-scroll')) rememberScroll();
  });

  /* ----------------------------------------------- auto-submit controls */
  // A checkbox in a form marked data-ajax saves in the background and reports
  // with a toast; the page does not move. Anything else submits the form, and
  // keeps your scroll position if the form asks for that.
  function saveInBackground(form, control) {
    var wasChecked = control.checked;
    // Read the form BEFORE disabling the control: a disabled field is left out of the data.
    var body = new URLSearchParams(new FormData(form)).toString();
    control.disabled = true;
    window.fetch(form.action, {
      method: 'POST',
      credentials: 'same-origin',
      headers: {
        'X-Requested-With': 'fetch',
        Accept: 'application/json',
        'Content-Type': 'application/x-www-form-urlencoded'
      },
      body: body
    })
      .then(function (res) {
        return res.json().then(
          function (data) { return { ok: res.ok && data.ok, message: data.message }; },
          function () { return { ok: false, message: 'That did not save. Please reload the page and try again.' }; }
        );
      })
      .then(function (result) {
        if (!result.ok) control.checked = !wasChecked;
        showToast(result.message || (result.ok ? 'Saved.' : 'That did not save.'), result.ok ? 'success' : 'error');
      })
      .catch(function () {
        control.checked = !wasChecked;
        showToast('Could not save. Check your connection and try again.', 'error');
      })
      .then(function () { control.disabled = false; });
  }

  /* ----------------------------------------------- People → Re-invite */
  // Sends in the background instead of reloading the page, so you keep your
  // place (and any search) in a long list. The button then reads "Invited ✓"
  // and the row shows how many days the link has left; pressing it again asks
  // first, so nobody gets two invitations by accident.
  function inviteDaysText(days) { return days + ' day' + (days === 1 ? '' : 's') + ' left'; }
  document.querySelectorAll('form[data-resend]').forEach(function (form) {
    form.addEventListener('submit', function (e) {
      if (!window.fetch) return; // plain form post; the server sends you back to this row
      e.preventDefault();
      var button = form.querySelector('button[type="submit"]');
      if (!button || button.disabled) return;
      var name = form.getAttribute('data-resend-name') || 'this member';
      var days = form.getAttribute('data-resend-days');
      if (days) {
        var sent = form.getAttribute('data-resend-sent') || 'already';
        var ask = name + ' was sent an invitation ' + sent + ' and it is still good for ' + days + ' day' +
          (days === '1' ? '' : 's') + '.\n\nSend another to ' + (form.getAttribute('data-resend-email') || 'them') + '?';
        if (!window.confirm(ask)) return;
      }
      var body = new URLSearchParams(new FormData(form)).toString();
      var label = button.textContent;
      button.disabled = true;
      button.textContent = 'Sending…';
      window.fetch(form.action, {
        method: 'POST',
        credentials: 'same-origin',
        headers: {
          'X-Requested-With': 'fetch',
          Accept: 'application/json',
          'Content-Type': 'application/x-www-form-urlencoded'
        },
        body: body
      })
        .then(function (res) {
          return res.json().then(
            function (data) { return { ok: res.ok && data.ok, data: data }; },
            function () { return { ok: false, data: {} }; }
          );
        })
        .then(function (result) {
          if (!result.ok) {
            button.textContent = label;
            showToast(result.data.message || 'The invitation was not sent. Reload the page and try again.', 'error');
            return;
          }
          var left = Number(result.data.daysLeft) || 14;
          button.textContent = 'Invited ✓';
          button.className = button.className.replace('btn-outline', 'btn-sent');
          button.setAttribute('aria-label', 'Invitation sent to ' + name + ', ' + left + ' days left. Send another');
          button.title = 'Sent just now. Click to send another.';
          form.setAttribute('data-resend-days', String(left));
          form.setAttribute('data-resend-sent', 'just now');
          var row = form.closest('tr');
          var pill = row && row.querySelector('[data-invite-left]');
          if (pill) { pill.textContent = inviteDaysText(left); pill.title = 'Invitation link works for ' + inviteDaysText(left).replace(' left', ''); pill.hidden = false; }
          showToast(result.data.message || 'Invitation sent.', 'success');
        })
        .catch(function () {
          button.textContent = label;
          showToast('Could not send. Check your connection and try again.', 'error');
        })
        .then(function () { button.disabled = false; });
    });
  });

  document.querySelectorAll('form[data-autosubmit] select, form[data-autosubmit] input[type="checkbox"]').forEach(function (control) {
    control.addEventListener('change', function () {
      var form = control.form;
      if (form.hasAttribute('data-ajax') && window.fetch && control.type === 'checkbox') {
        saveInBackground(form, control);
        return;
      }
      if (form.hasAttribute('data-keep-scroll')) rememberScroll();
      form.submit();
    });
  });
})();
