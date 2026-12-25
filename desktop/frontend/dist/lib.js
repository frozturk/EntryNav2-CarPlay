// Helpers without DOM. The tests load this file in node.

export var REPO = 'https://github.com/oguzkarcan/EntryNav2-CarPlay';

export var ERROR_CODES = ['no_cable', 'unit_not_found', 'ssh_closed', 'auth_failed', 'host_key_changed',
  'not_connected', 'not_entrynav2', 'compat_blocked', 'connection_lost', 'job_running', 'no_space',
  'install_failed', 'checksum_mismatch', 'signature_invalid', 'offline', 'rate_limited',
  'update_location', 'cancelled', 'invalid_input', 'internal'];

// The backend rejects with "code: detail". Anything else becomes code "unknown" with the whole text.
export function parseError(err) {
  var text = '';
  if (typeof err === 'string') text = err;
  else if (err && typeof err.message === 'string') text = err.message;
  else if (err !== undefined && err !== null) text = String(err);
  text = text.trim();
  var m = /^([a-z0-9_]+)(?::\s*([\s\S]*))?$/.exec(text);
  if (m && ERROR_CODES.indexOf(m[1]) >= 0) return { code: m[1], detail: (m[2] || '').trim() };
  return { code: 'unknown', detail: text };
}

// Returns the normalized address if it is inside the project on GitHub, otherwise "".
export function repoUrl(url) {
  var u;
  try { u = new URL(String(url)); } catch (e) { return ''; }
  if (u.origin !== 'https://github.com' || u.username || u.password) return '';
  var base = new URL(REPO).pathname;
  if (u.pathname !== base && u.pathname.indexOf(base + '/') !== 0) return '';
  return u.href;
}

// Inline Markdown: `code`, **bold**, [text](link), ![alt](image). Everything else stays text.
export function parseInline(text, depth) {
  var out = [];
  var re = /`([^`\n]+)`|\*\*([^*\n]+)\*\*|!?\[([^\[\]\n]*)\]\(([^()\s]+)\)/g;
  var last = 0, m;
  function plain(s) { if (s) out.push({ t: 'text', text: s }); }
  while ((m = re.exec(text))) {
    plain(text.slice(last, m.index));
    last = re.lastIndex;
    if (m[1] !== undefined) out.push({ t: 'code', text: m[1] });
    else if (m[2] !== undefined) out.push({ t: 'bold', kids: depth ? [{ t: 'text', text: m[2] }] : parseInline(m[2], 1) });
    else {
      var href = m[0].charAt(0) === '!' ? '' : repoUrl(m[4]);
      if (href) out.push({ t: 'link', text: m[3] || href, href: href });
      else plain(m[3]);
    }
  }
  plain(text.slice(last));
  return out;
}

// Block Markdown: headings, lists, paragraphs, code blocks; tables stay as plain text.
export function parseMarkdown(src) {
  var lines = String(src || '').slice(0, 60000).replace(/\r\n?/g, '\n').split('\n');
  var out = [], para = [], i = 0;
  function flush() {
    if (para.length) out.push({ t: 'p', kids: parseInline(para.join(' ')) });
    para = [];
  }
  while (i < lines.length) {
    var line = lines[i], m;
    if (/^\s*(```|~~~)/.test(line)) {
      flush();
      var code = [];
      for (i++; i < lines.length && !/^\s*(```|~~~)/.test(lines[i]); i++) code.push(lines[i]);
      i++;
      out.push({ t: 'pre', text: code.join('\n') });
      continue;
    }
    if (/^\s*\|/.test(line)) {
      flush();
      var rows = [];
      for (; i < lines.length && /^\s*\|/.test(lines[i]); i++) {
        if (!/^[\s|:-]+$/.test(lines[i])) rows.push(lines[i].trim());
      }
      out.push({ t: 'pre', text: rows.join('\n') });
      continue;
    }
    if ((m = /^\s{0,3}(#{1,6})\s+(.*)$/.exec(line))) {
      flush();
      out.push({ t: 'h', level: m[1].length, kids: parseInline(m[2].replace(/\s#+\s*$/, '')) });
    } else if ((m = /^\s*(?:([-*+])|\d{1,9}[.)])\s+(.*)$/.exec(line)) && !/^\s*([-*])(\s*\1){2,}\s*$/.test(line)) {
      flush();
      var type = m[1] ? 'ul' : 'ol';
      var prev = out[out.length - 1];
      if (!prev || prev.t !== type || prev.closed) { prev = { t: type, items: [] }; out.push(prev); }
      var item = m[2];
      // Indented lines that follow belong to the same item.
      while (i + 1 < lines.length && /^\s{2,}\S/.test(lines[i + 1]) && !/^\s*([-*+]|\d{1,9}[.)])\s/.test(lines[i + 1])) {
        item += ' ' + lines[++i].trim();
      }
      prev.items.push(parseInline(item));
    } else if (/^\s*$/.test(line) || /^\s*([-*_])(\s*\1){2,}\s*$/.test(line)) {
      flush();
    } else {
      para.push(line.replace(/^\s*>\s?/, '').trim());
    }
    i++;
  }
  flush();
  return out;
}

function parseVersion(v) {
  var m = /^v?(\d+)\.(\d+)\.(\d+)(?:-([0-9A-Za-z.-]+))?(?:\+.*)?$/.exec(String(v || '').trim());
  return m ? { n: [+m[1], +m[2], +m[3]], pre: m[4] ? m[4].split('.') : [] } : null;
}

// Semantic version order: -1, 0, 1, or null when one of them is not a version.
export function compareVersions(a, b) {
  var x = parseVersion(a), y = parseVersion(b), i;
  if (!x || !y) return null;
  for (i = 0; i < 3; i++) if (x.n[i] !== y.n[i]) return x.n[i] < y.n[i] ? -1 : 1;
  if (!x.pre.length || !y.pre.length) return x.pre.length === y.pre.length ? 0 : x.pre.length ? -1 : 1;
  for (i = 0; i < Math.max(x.pre.length, y.pre.length); i++) {
    var p = x.pre[i], q = y.pre[i];
    if (p === undefined) return -1;
    if (q === undefined) return 1;
    if (p === q) continue;
    var pn = /^\d+$/.test(p), qn = /^\d+$/.test(q);
    if (pn && qn) { if (+p !== +q) return +p < +q ? -1 : 1; continue; }
    if (pn !== qn) return pn ? -1 : 1;
    return p < q ? -1 : 1;
  }
  return 0;
}

export function sameVersion(a, b) {
  var c = compareVersions(a, b);
  return c === null ? String(a).replace(/^v/, '') === String(b).replace(/^v/, '') : c === 0;
}

// Which word the install button gets: install, update, reinstall or back.
export function installAction(tag, installed) {
  if (!installed || installed === '?') return 'install';
  if (sameVersion(tag, installed)) return 'reinstall';
  var c = compareVersions(tag, installed);
  return c === null ? 'install' : c > 0 ? 'update' : 'back';
}
