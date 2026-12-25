// Building blocks. Untrusted text (device output, errors, release notes) only ever becomes text nodes.
import { parseMarkdown, repoUrl } from './lib.js';
import { S, t } from './state.js';

export function $(id) { return document.getElementById(id); }

export function add(node, kids) {
  kids.forEach(function (k) {
    if (k === null || k === undefined || k === false || k === '') return;
    if (Array.isArray(k)) add(node, k);
    else node.appendChild(typeof k === 'object' ? k : document.createTextNode(String(k)));
  });
  return node;
}

export function h(tag, attrs) {
  var node = document.createElement(tag);
  Object.keys(attrs || {}).forEach(function (k) {
    var v = attrs[k];
    if (v === null || v === undefined || v === false) return;
    if (k.slice(0, 2) === 'on') node.addEventListener(k.slice(2), v);
    else if (k === 'value' || k === 'checked' || k === 'selected') node[k] = v;
    else node.setAttribute(k, v === true ? '' : String(v));
  });
  return add(node, Array.prototype.slice.call(arguments, 2));
}

export function svg(tag, attrs) {
  var node = document.createElementNS('http://www.w3.org/2000/svg', tag);
  Object.keys(attrs || {}).forEach(function (k) { node.setAttribute(k, attrs[k]); });
  return add(node, Array.prototype.slice.call(arguments, 2));
}

// One set, drawn on a 24 px grid with one line width.
var ICONS = {
  connect: 'M9 3v5M15 3v5M6 8h12v3a6 6 0 0 1-12 0zM12 17v4',
  compat: 'M12 3l8 3v5c0 5-3.4 8.4-8 10-4.600-1.600-8-5-8-10V6zM8.500 12l2.500 2.500 4.500-5',
  versions: 'M12 3v11M7.500 10l4.500 4.500 4.500-4.500M4 17v3h16v-3',
  logs: 'M6 3h9l4 4v14H6zM14.500 3v5H19M9.500 12.500h6M9.500 16.500h6',
  about: 'M12 3a9 9 0 1 0 0 18 9 9 0 0 0 0-18zM12 11v5.500M12 7.500v.1',
  ok: 'M12 3a9 9 0 1 0 0 18 9 9 0 0 0 0-18zM8 12.200l2.800 2.800L16 9.500',
  stop: 'M8.300 3h7.400L21 8.300v7.400L15.700 21H8.300L3 15.700V8.300zM9 9l6 6M15 9l-6 6',
  warn: 'M12 3.500L22 20.500H2zM12 10v5M12 17.700v.1',
  tick: 'M5 12.500l4.500 4.500L19 7.500',
  cross: 'M6 6l12 12M18 6L6 18'
};
export function icon(name) {
  return svg('svg', { viewBox: '0 0 24 24', 'class': 'icon', 'aria-hidden': 'true' }, svg('path', { d: ICONS[name] }));
}

// A button that stays focusable while it is disabled, and does nothing then.
// kind: primary (one per screen), '' (default), quiet (text only), danger, danger-line
export function button(id, label, onClick, o) {
  o = o || {};
  return h('button', {
    type: 'button', id: id, 'class': 'btn ' + (o.kind || ''), 'aria-disabled': o.off ? 'true' : null, 'aria-describedby': o.describedby,
    'aria-label': o.name,
    onclick: function (e) {
      if (e.currentTarget.getAttribute('aria-disabled') === 'true') return;
      onClick(e);
    }
  }, label);
}

// Pages open in the browser of the system, never inside the app, so these are not <a href>.
export function openUrl(url) {
  var safe = repoUrl(url);
  if (safe) window.go.main.App.OpenURL(safe).catch(function () {});
}
export function link(id, label, url) {
  return h('button', { type: 'button', role: 'link', id: id, 'class': 'link', onclick: function () { openUrl(url); } }, label);
}

export function row() { return h('div', { 'class': 'row' }, Array.prototype.slice.call(arguments)); }
export function para(text, cls) { return h('p', { 'class': cls }, text); }
export function pre(text) { return h('pre', { tabindex: '0', lang: 'en' }, text); }
export function path(text) { return h('p', { 'class': 'path', translate: 'no' }, text); }

export function details(id, label, content, defaultOpen) {
  var node = h('details', null, h('summary', { id: id }, label), h('div', { 'class': 'details-body' }, content));
  node.open = S.open[id] === undefined ? !!defaultOpen : S.open[id];
  node.addEventListener('toggle', function () { S.open[id] = node.open; });
  return node;
}

export function check(id, label, checked, onChange, off) {
  return h('label', { 'class': 'check' + (off ? ' off' : ''), 'for': id },
    h('input', { type: 'checkbox', id: id, name: id, checked: checked, disabled: off, onchange: function (e) { onChange(e.target.checked); } }),
    h('span', null, label));
}

// The one heading of a screen. tone: ok, warn, stop or nothing.
export function title(text, tone) {
  return h('h1', { tabindex: '-1', id: 'title', 'class': tone ? 'tone ' + tone : null }, tone && icon(tone), h('span', null, text));
}

// A short message inside a screen: an icon and text, no box.
export function message(tone, body) {
  return h('div', { 'class': 'message ' + tone }, icon(tone === 'info' ? 'about' : tone), h('div', null, body));
}

export function guide(prefix, n) {
  var ol = h('ol', { 'class': 'guide' });
  for (var i = 1; i <= n; i++) ol.appendChild(h('li', null, t(prefix + '.' + i)));
  return ol;
}

// Sentences of the backend about the state of the car after a failed job (internal/unit/job.go).
// The original text always stays visible in the details.
var JOB_STATES = [
  ['Nothing was changed on the head unit.', 'job.unchanged'],
  ['The previous version is installed again.', 'job.rolledBack'],
  ['The incomplete installation was removed.', 'job.notInstalled'],
  ['The previous state could NOT be restored', 'job.partial'],
  ['The state of the head unit is not known', 'job.unknown']
];
function jobState(detail) {
  var hit = JOB_STATES.filter(function (j) { return detail.indexOf(j[0]) >= 0; })[0];
  return hit ? t(hit[1]) : '';
}
// The way back worked but the unit's system partition stayed writable: it has to be restarted.
var STILL_WRITABLE = 'could not be made read-only again';
export function stillWritable(e) {
  return !!e && String(e.detail || '').indexOf(STILL_WRITABLE) >= 0;
}
export function errorBody(e, id) {
  var state = jobState(e.detail);
  return [state && h('p', { 'class': 'strong' }, state),
    para(t(stillWritable(e) ? 'job.writable' : 'err.' + e.code + '.text')),
    e.detail && details(id, t('common.details'), pre(e.detail), true)];
}

function mdInline(nodes) {
  return nodes.map(function (n) {
    if (n.t === 'code') return h('code', null, n.text);
    if (n.t === 'bold') return h('strong', null, mdInline(n.kids));
    if (n.t === 'link') return link(null, n.text, n.href);
    return n.text;
  });
}
export function markdown(src) {
  return h('div', { 'class': 'md', lang: 'en' }, parseMarkdown(src).map(function (b) {
    if (b.t === 'h') return h('h3', null, mdInline(b.kids));
    if (b.t === 'pre') return pre(b.text);
    if (b.t === 'p') return h('p', null, mdInline(b.kids));
    return h(b.t, null, b.items.map(function (it) { return h('li', null, mdInline(it)); }));
  }));
}

export function fmtDate(iso) {
  var d = new Date(iso);
  return isNaN(d) ? '' : new Intl.DateTimeFormat(S.lang, { day: 'numeric', month: 'long', year: 'numeric' }).format(d);
}
export function fmtSize(bytes) {
  return bytes > 0 ? new Intl.NumberFormat(S.lang, { maximumFractionDigits: 1 }).format(bytes / 1048576) + '\u00a0MB' : '';
}

// Turkish writes %42, English 42%.
export function fmtPercent(n) {
  return n >= 0 ? new Intl.NumberFormat(S.lang, { style: 'percent' }).format(n / 100) : '';
}

var lastSaid = '';
export function say(text) {
  // The same text twice would not be read again without a change.
  lastSaid = text === lastSaid ? text + '\u00a0' : text;
  $('status').textContent = lastSaid;
}

// Asks before something changes in the car. Every box in o.checks must be ticked first.
export function openDialog(o) {
  var root = $('dialogs');
  if (root.firstChild) return;
  var opener = document.activeElement && document.activeElement.id;
  var boxes = (o.checks || []).map(function (label, i) { return check('dlg-check-' + i, label, false, update); });
  var ok = button('dlg-ok', o.confirm, function () { close(); o.onConfirm(); },
    { kind: o.danger ? 'danger' : 'primary', off: boxes.length > 0, describedby: boxes.length ? 'dlg-need' : null });
  var dlg = h('dialog', { 'aria-labelledby': 'dlg-title' },
    h('h2', { id: 'dlg-title' }, o.title), o.body,
    boxes.length > 0 && h('fieldset', { 'class': 'checks' }, h('legend', { id: 'dlg-need' }, t('install.needChecks')), boxes),
    h('div', { 'class': 'row end' }, button('dlg-cancel', o.cancel || t('common.cancel'), close), ok));

  function update() {
    var all = boxes.every(function (b) { return b.querySelector('input').checked; });
    if (all) ok.removeAttribute('aria-disabled'); else ok.setAttribute('aria-disabled', 'true');
  }
  function close() {
    if (!dlg.parentNode) return;
    if (dlg.close) dlg.close();
    root.removeChild(dlg);
    $('shell').inert = false;
    ((opener && $(opener)) || $('main')).focus();
  }
  dlg.addEventListener('cancel', function (e) { e.preventDefault(); close(); });
  root.appendChild(dlg);
  if (dlg.showModal) dlg.showModal();
  else {
    // Old web views have no modal dialog.
    dlg.setAttribute('open', '');
    dlg.setAttribute('role', 'dialog');
    dlg.setAttribute('aria-modal', 'true');
    dlg.className = 'plain';
    $('shell').inert = true;
    dlg.addEventListener('keydown', function (e) { if (e.key === 'Escape') close(); });
  }
  (boxes.length ? $('dlg-check-0') : $('dlg-cancel')).focus();
}
