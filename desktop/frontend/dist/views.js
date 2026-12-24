// Single-screen layout: top petrol bar, two columns (Versions/Operation + Connection/Compat/Logs), quiet footer.
import { REPO, installAction, repoUrl, sameVersion } from './lib.js';
import {
  S, busy, changesCar, errorTitle, findRelease, has, linkState, linkText, lostResult, newestStable, releases, running, t,
  usable, verdict, versionText
} from './state.js';
import {
  $, add, button, check, details, errorBody, fmtDate, fmtPercent, fmtSize, guide, h, icon, link, markdown, message, openUrl, para, path, pre, row, svg, title
} from './ui.js';
import * as act from './actions.js';

// ---------------------------------------------------------------- top bar

var wire = null;
function buildTopbar() {
  var cable = 'M46 44 C68 44 66 24 92 24 S112 36 128 36';
  wire = svg('svg', { viewBox: '0 0 188 62', 'aria-hidden': 'true' },
    svg('path', { 'class': 'line', d: 'M9 10h30a3 3 0 0 1 3 3v29H6V13a3 3 0 0 1 3-3zM2 48h44l-3 5H5z' }),
    svg('g', { 'class': 'pull' }, svg('path', { 'class': 'cable', d: cable }), svg('path', { 'class': 'flow', d: cable })),
    svg('path', { 'class': 'plug', d: 'M126 30h9v3h4v6h-4v3h-9z' }),
    svg('path', { 'class': 'line unit', d: 'M143 14h40a3 3 0 0 1 3 3v33a3 3 0 0 1-3 3h-40a3 3 0 0 1-3-3V17a3 3 0 0 1 3-3z' }),
    svg('path', { 'class': 'tiles', d: 'M147 21h9v8h-9zM158.500 21h9v8h-9zM170 21h9v8h-9zM147 32h9v8h-9zM158.500 32h9v8h-9zM170 32h9v8h-9z' }),
    svg('path', { 'class': 'lock', d: 'M156 32h14v10h-14zM158.500 32v-3.500a4.500 4.500 0 0 1 9 0V32' }));
  $('topbar').appendChild(h('div', { 'class': 'bar-left' },
    h('div', { 'class': 'brand' }, h('strong', { id: 'brand-name', translate: 'no' }), h('span', { id: 'brand-sub' })),
    h('div', { 'class': 'wiring', id: 'wiring' }, wire,
      h('div', { 'class': 'wiring-text' }, h('strong', { id: 'wire-state' }), h('span', { id: 'wire-host' })))));
  $('topbar').appendChild(h('div', { 'class': 'bar-right', id: 'bar-right' }));
}

function drawTopbar() {
  if (!wire) buildTopbar();
  var state = linkState();
  $('brand-name').textContent = t('app.name');
  $('brand-sub').textContent = t('app.sub');
  $('wiring').className = 'wiring ' + state;
  $('wire-state').textContent = t('wire.' + state);
  $('wire-host').textContent = S.unit
    ? S.unit.host + (S.unit.installedVersion ? ' · ' + versionText(S.unit.installedVersion) : '')
    : (S.host ? S.host.trim() : '');
  $('skip').textContent = t('nav.skip');

  var right = $('bar-right');
  right.textContent = '';
  if (S.appUpdate && !running()) {
    right.appendChild(h('button', {
      type: 'button', id: 'bar-update', 'class': 'bar-btn', onclick: act.openAboutDialog
    }, t('about.available', { version: versionText(S.appUpdate.version) })));
  }
  right.appendChild(h('div', { 'class': 'langs', role: 'group', 'aria-label': t('lang.label') }, [['tr', 'Türkçe'], ['en', 'English']].map(function (l) {
    return h('button', {
      type: 'button', id: 'lang-' + l[0], lang: l[0], 'aria-pressed': S.lang === l[0] ? 'true' : 'false', onclick: function () { act.setLang(l[0]); }
    }, l[1]);
  })));
}

// ---------------------------------------------------------------- strips

function drawStrips() {
  var root = $('strips'), kid = null;
  root.textContent = '';
  if (S.restartError) {
    kid = h('div', { 'class': 'strip stop' }, h('div', null, h('strong', null, errorTitle(S.restartError)), errorBody(S.restartError, 'restart-detail')),
      button('restart-error-close', t('common.close'), function () { S.restartError = null; render(); }));
  } else if (S.needsRestart && S.unit && !S.op) {
    kid = h('div', { 'class': 'strip warn' }, h('span', null, t('restart.pending')),
      button('strip-restart', S.restartBusy ? t('common.working') : t('restart.open'), act.askRestart, { off: busy() }));
  } else if (S.note) {
    kid = h('div', { 'class': 'strip' }, h('span', null, S.note));
  }
  if (kid) root.appendChild(kid);
}

// ---------------------------------------------------------------- left column: versions / operation

function viewVersions() {
  var none = !releases().length;
  var out = [
    h('div', { 'class': 'sec-head' },
      h('h1', { tabindex: '-1', id: 'title' }, t('versions.title')),
      !S.listError && button('reload', t('versions.reload'), act.loadReleases, { off: S.listLoading || running(), kind: 'quiet' }))
  ];
  if (S.list && S.list.offline) out.push(message('info', para(t('versions.offline'))));
  if (S.listError) {
    out.push(message('stop', [h('p', { 'class': 'strong' }, errorTitle(S.listError)), errorBody(S.listError, 'list-detail'),
      row(button('list-retry', t('common.retry'), act.loadReleases, { off: S.listLoading, kind: none ? 'primary' : '' }))]));
  }
  out.push(h('div', { 'class': 'filterbar' },
    h('fieldset', null, h('legend', { 'class': 'sr' }, t('versions.filter')), ['stable', 'beta', 'prerelease'].map(function (c) {
      return check('ch-' + c, t('channel.' + c), S.channels[c], function (on) { S.channels[c] = on; render(); });
    }))));
  if (S.channels.beta || S.channels.prerelease) out.push(message('warn', para(t('versions.preWarn'))));
  if (!S.unit) out.push(para(t('versions.needConnect'), 'hint'));

  var shown = releases().filter(function (r) { return S.channels[r.channel]; });
  if (S.listLoading && none) out.push(para(t('versions.loading'), 'soft'));
  else if (shown.length) out.push(h('ul', { 'class': 'releases' }, shown.map(releaseItem)));
  else if (!S.listError) out.push(para(t(none ? 'versions.noneAtAll' : 'versions.empty'), 'soft'));

  if (S.unit && S.unit.installedVersion) {
    out.push(h('div', { 'class': 'uninstall-bar' },
      S.unit.hasBackup ? [
        check('keep-settings', t('remove.keep'), S.keepSettings, function (on) { S.keepSettings = on; }, busy()),
        button('remove', t('remove.button'), act.askUninstall, { kind: 'danger-line', off: busy() || S.unit.jobRunning })
      ] : para(t('remove.noBackup'), 'hint')));
  }
  return out;
}

function releaseItem(r) {
  var installed = S.unit ? S.unit.installedVersion : '', key = 'rel-' + r.tag, best = r === newestStable();
  var isInstalled = installed && installed !== '?' && sameVersion(r.tag, installed);
  var blocked = S.reports[r.tag] && !verdict(r.tag).ok, noNet = !usable(r), action = installAction(r.tag, installed);
  function named(label) { return label + ': ' + r.tag; }
  return h('li', null,
    h('div', { 'class': 'release-text' },
      h('h3', { translate: 'no' }, r.tag),
      h('p', { 'class': 'meta' },
        isInstalled && h('span', { 'class': 'ok-text' }, t('versions.installed')),
        r.latest && h('span', { 'class': 'strong' }, t('versions.latest')),
        r.channel !== 'stable' && h('span', { 'class': 'warn-text' }, r.channel === 'beta' ? t('channel.beta') : t('versions.pre')),
        h('span', null, fmtDate(r.publishedAt)), h('span', null, fmtSize(r.size)),
        r.downloaded && h('span', null, t(S.unit ? 'versions.downloaded' : 'versions.ready'))),
      blocked && para(t('versions.blocked'), 'stop-text'),
      noNet && para(t('versions.needsNet'), 'soft')),
    h('div', { 'class': 'release-act' },
      !r.downloaded && button(key + '-get', t('versions.download'), function () { act.doDownload(r.tag); },
        { off: busy() || noNet, kind: S.unit ? 'quiet' : best ? 'primary' : '', name: named(t('versions.download')) }),
      S.unit && button(key + '-install', t('act.' + action), function () { act.askInstall(r); }, {
        kind: best && (action === 'install' || action === 'update') ? 'primary' : '', name: named(t('act.' + action)),
        off: busy() || S.unit.jobRunning || blocked || noNet
      })),
    details(key + '-notes', t('versions.notes'), [
      r.notes ? markdown(r.notes) : para(t('versions.noNotes'), 'soft'),
      repoUrl(r.url) && h('p', null, link(key + '-url', t('versions.github'), r.url))]));
}

// ---------------------------------------------------------------- operation (replaces left column)

function opTitle(op) {
  if (op.running) return { text: t('op.' + op.kind, { tag: op.tag }) };
  if (op.error) return op.error.code === 'connection_lost' && changesCar(op) ? { text: t('lost.title'), tone: 'warn' } : { text: errorTitle(op.error), tone: 'stop' };
  if (op.kind === 'install') return { text: t('op.installDone', { tag: op.tag }), tone: 'ok' };
  if (op.kind === 'uninstall') return { text: t('op.uninstallDone'), tone: 'ok' };
  return { text: t('op.appupdateDone'), tone: 'ok' };
}

function viewOp() {
  var op = S.op, head = opTitle(op), out = [title(head.text, head.tone)];
  var log = (op.running || op.lines > 0) && details('op-log-more', t('op.log'), op.log);
  if (op.running) {
    return out.concat(h('ol', { 'class': 'steps', id: 'op-steps' }), h('div', { id: 'op-actions' }), log);
  }
  if (op.error) {
    var code = op.error.code;
    if (code === 'connection_lost' && changesCar(op)) {
      return out.concat(para(t('lost.text'), 'lead'), guide('lost', 3),
        row(button('op-reconnect', t('lost.reconnect'), function () { act.connect(false); }, { kind: 'primary', off: busy() })), log);
    }
    var gone = ['not_connected', 'connection_lost', 'host_key_changed'].indexOf(code) >= 0;
    return out.concat(errorBody(op.error, 'op-detail'), row(
      !gone && op.again && button('op-again', t('common.retry'), op.again, { kind: 'primary', off: busy() }),
      button('op-close', t('op.backToVersions'), act.closeOp, { kind: !gone && op.again ? '' : 'primary' })),
      op.steps.length > 1 && h('ol', { 'class': 'steps' }, stepList(op)), log);
  }
  if (op.kind === 'appupdate') return out;
  var ask = op.result.needsRestart && S.needsRestart && S.unit;
  return out.concat(
    ask && [h('h2', null, t('restart.title')), para(t('restart.text') + ' ' + t('restart.black')), para(t('restart.park'))],
    row(ask && button('op-restart', S.restartBusy ? t('common.working') : t('restart.now'), act.doRestart, { kind: 'primary', off: busy() }),
      button('op-close', ask ? t('restart.later') : t('op.backToVersions'), act.closeOp, { kind: ask ? '' : 'primary', off: S.restartBusy })),
    op.result.backupPath && h('div', null, para(t('op.backup'), 'soft'), path(op.result.backupPath)), log);
}

function stepName(id) { return has('step.' + id) ? t('step.' + id) : id; }

function stepList(op) {
  return op.steps.map(function (s) {
    var now = s.state === 'running', mark = { done: 'tick', failed: 'cross' }[s.state];
    var bar = now && h('progress', { max: '100', 'aria-label': stepName(s.id) });
    if (now && s.percent >= 0) bar.value = s.percent;
    return h('li', { 'class': s.state }, h('span', { 'class': 'mark' }, mark && icon(mark)),
      h('span', { 'class': 'name' }, stepName(s.id), h('span', { 'class': 'sr' }, ', ' + t('state.' + s.state))),
      now && [bar, h('span', { 'class': 'pct' }, fmtPercent(s.percent))]);
  });
}

export function drawOpSteps() {
  var ol = $('op-steps');
  if (!ol || !S.op) return;
  var key = S.lang + S.op.steps.map(function (s) { return s.id + s.state; }).join();
  var now = S.op.steps.filter(function (s) { return s.state === 'running'; });
  if (ol.getAttribute('data-key') === key) {
    var bars = ol.querySelectorAll('progress'), pct = ol.querySelectorAll('.pct');
    now.forEach(function (s, i) {
      if (s.percent >= 0) bars[i].value = s.percent; else bars[i].removeAttribute('value');
      pct[i].textContent = fmtPercent(s.percent);
    });
    return;
  }
  ol.setAttribute('data-key', key);
  ol.textContent = '';
  add(ol, stepList(S.op));
}

export function drawOpActions() {
  var box = $('op-actions'), op = S.op;
  if (!box || !op) return;
  var focused = document.activeElement && document.activeElement.id === 'op-cancel';
  box.textContent = '';
  box.appendChild(button('op-cancel', op.cancelling ? t('op.cancelling') : t('common.cancel'), act.cancelOp,
    { off: op.locked || op.cancelling, describedby: op.locked ? 'op-locked' : null }));
  if (op.locked) box.appendChild(h('p', { 'class': 'warn-text', id: 'op-locked' }, t('op.locked')));
  if (focused) $('op-cancel').focus();
}

// ---------------------------------------------------------------- right column: connection + compat + logs

var GUIDES = { nocable: ['cable', 4], missing: ['missing', 4], ssh: ['ssh', 4] };
var TONES = { connected: 'ok', nocable: 'warn', missing: 'warn', ssh: 'stop', refused: 'stop' };

function secConnect() {
  var state = linkState(), text = linkText(), err = S.connectError;
  var keyChanged = state === 'refused' && err.code === 'host_key_changed';
  var tone = TONES[state];
  var head = h('div', { 'class': 'sec-head' },
    h('h2', { id: 'conn-title', tabindex: '-1', 'class': tone ? 'tone ' + tone : null }, tone && icon(tone), h('span', null, text.title)),
    S.unit && button('disconnect', t('connect.disconnect'), act.disconnect, { off: busy(), kind: 'quiet' }));
  var out = [head];

  if (S.unit) {
    var u = S.unit, lost = lostResult();
    if (u.jobRunning) {
      out.push(message('warn', [h('p', { 'class': 'strong' }, t('connect.jobTitle')), para(t('connect.jobText')),
        row(button('job-refresh', t('connect.refresh'), function () { act.refreshUnit().then(act.watchJob); }, { off: busy() }))]));
    } else if (lost) {
      out.push(message(lost.ok ? 'ok' : 'stop', [h('p', { 'class': 'strong' }, lost.title), para(lost.text),
        row(lost.ok && button('lost-restart', t('restart.open'), act.askRestart, { kind: 'primary', off: busy() }),
          button('lost-close', t('common.close'), function () { S.lost = null; render(); }))]));
    }
    out.push(
      h('dl', { 'class': 'facts' },
        h('dt', null, t('connect.factIp')), h('dd', null, u.host),
        h('dt', null, t('connect.factVer')), h('dd', null, versionText(u.installedVersion)),
        h('dt', null, t('connect.factFw')), h('dd', null, u.firmware || t('connect.unknownFw'))),
      u.fingerprint && details('fp', t('common.details'), [para(t('connect.factKey'), 'hint'), path(u.fingerprint)]));
    return h('section', { 'class': 'sec' }, out);
  }

  out.push(para(text.text, 'lead'));
  if (GUIDES[state]) out.push(guide(GUIDES[state][0], GUIDES[state][1]));
  if (keyChanged) {
    out.push(h('p', { 'class': 'strong' }, t('key.warn')),
      h('dl', { 'class': 'facts wide' }, h('dt', null, t('key.finger')), h('dd', { 'class': 'mono', translate: 'no' }, err.detail)),
      row(button('key-accept', t('key.accept'), function () { act.connect(true); }, { kind: 'danger', off: busy() }),
        button('search', t('connect.search'), act.discover, { off: busy() })));
    return h('section', { 'class': 'sec' }, out);
  }
  if (state === 'refused' && err.detail) out.push(details('conn-detail', t('common.details'), pre(err.detail)));
  out.push(connectForm(state));
  return h('section', { 'class': 'sec' }, out);
}

function connectForm(state) {
  var authBad = S.connectError && S.connectError.code === 'auth_failed';
  var hostBad = S.formError === 'connect.ipMissing', portBad = S.formError === 'connect.portBad';
  var found = (S.discovery && S.discovery.hosts) || [];
  var searchFirst = !S.hostTyped && (state === 'nocable' || state === 'missing' || state === 'ssh');
  return h('form', { novalidate: true, autocomplete: 'off', 'class': 'form', onsubmit: function (e) { e.preventDefault(); act.connect(false); } },
    found.length > 1 && h('fieldset', { 'class': 'found' }, h('legend', null, t('connect.list')), found.map(function (f, i) {
      return h('label', { 'for': 'found-' + i, 'class': 'check' },
        h('input', {
          type: 'radio', name: 'found', id: 'found-' + i, checked: S.host.trim() === f.host, onchange: function () {
            S.host = f.host; S.hostTyped = false; S.connectError = null; S.formError = null; render();
          }
        }), h('span', null, h('b', null, f.host), ' ', h('span', { 'class': f.sshOpen ? 'soft' : 'stop-text' }, t(f.sshOpen ? 'connect.sshOpen' : 'connect.sshShut'))));
    })),
    h('div', { 'class': 'field' }, h('label', { 'for': 'host' }, t('connect.ip')),
      h('input', {
        id: 'host', name: 'host', type: 'text', value: S.host, placeholder: '169.254.1.0', spellcheck: 'false', autocapitalize: 'off', autocorrect: 'off',
        autocomplete: 'off', 'aria-describedby': 'host-hint', 'aria-invalid': hostBad ? 'true' : null,
        oninput: function (e) {
          S.host = e.target.value;
          S.hostTyped = S.host.trim() !== '';
          S.connectError = null;
          S.formError = null;
          render();
        }
      }),
      h('p', { id: 'host-hint', 'class': hostBad ? 'field-bad' : 'hint' }, t(hostBad ? 'connect.ipMissing' : 'connect.ipHint'))),
    h('div', { 'class': 'field' }, h('label', { 'for': 'password' }, t('connect.password')),
      h('div', { 'class': 'join' },
        h('input', {
          id: 'password', name: 'unit-password', type: S.showPassword ? 'text' : 'password', value: S.password, spellcheck: 'false', autocapitalize: 'off',
          autocorrect: 'off', autocomplete: 'off', 'aria-describedby': 'password-hint', 'aria-invalid': authBad ? 'true' : null,
          oninput: function (e) {
            var could = S.password === S.defaultPassword;
            S.password = e.target.value;
            S.passwordTyped = true;
            if (could !== (S.password === S.defaultPassword)) render();
          }
        }),
        button('show-password', t(S.showPassword ? 'connect.hide' : 'connect.show'), function () { S.showPassword = !S.showPassword; render(); },
          { name: t(S.showPassword ? 'connect.hide' : 'connect.show') + ': ' + t('connect.password') })),
      S.password === S.defaultPassword ? h('p', { id: 'password-hint', 'class': 'hint' }, t('connect.passwordHint'))
        : button('reset-password', t('connect.reset'), function () { S.password = S.defaultPassword; render(); $('password').focus(); }, { kind: 'quiet' })),
    details('adv', t('connect.advanced'), h('div', { 'class': 'field' }, h('label', { 'for': 'port' }, t('connect.port')),
      h('input', {
        id: 'port', name: 'port', type: 'text', inputmode: 'numeric', autocomplete: 'off', value: S.port, 'aria-invalid': portBad ? 'true' : null,
        'aria-describedby': portBad ? 'port-bad' : null, oninput: function (e) { S.port = e.target.value.trim(); }
      }), portBad && h('p', { id: 'port-bad', 'class': 'field-bad' }, t('connect.portBad')))),
    row(
      h('button', { id: 'connect-go', type: 'submit', 'class': 'btn' + (searchFirst ? '' : ' primary'), 'aria-disabled': busy() ? 'true' : null },
        S.connecting ? t('connect.connecting') : t('connect.go')),
      button('search', S.discovering ? t('connect.searching') : t('connect.search'), act.discover, { kind: searchFirst ? 'primary' : '', off: S.discovering || busy() })));
}

function secCompat() {
  var rep = S.reports[S.compatTag], v = rep && verdict(S.compatTag), picked = findRelease(S.compatTag);
  var out = [
    h('div', { 'class': 'sec-head' },
      h('h2', { 'class': v ? 'tone ' + v.tone : null }, v && icon(v.tone), h('span', null, t('compat.title'))),
      v && h('span', { 'class': v.tone === 'ok' ? 'ok-text' : v.tone === 'warn' ? 'warn-text' : 'stop-text' }, v.title))
  ];
  if (!S.unit) {
    out.push(para(t('compat.needConnect'), 'hint'));
    return h('section', { 'class': 'sec' }, out);
  }
  if (!releases().length) {
    out.push(para(t(S.listLoading ? 'versions.loading' : 'compat.noRelease'), 'hint'));
    return h('section', { 'class': 'sec' }, out);
  }
  out.push(
    h('div', { 'class': 'field' }, h('label', { 'for': 'compat-tag', 'class': 'sr' }, t('compat.version')),
      h('div', { 'class': 'join' },
        h('select', { id: 'compat-tag', name: 'version', onchange: function (e) { S.compatTag = e.target.value; render(); } },
          ['stable', 'beta', 'prerelease'].map(function (c) {
            var list = releases().filter(function (r) { return r.channel === c; });
            return list.length > 0 && h('optgroup', { label: t('channel.' + c) }, list.map(function (r) {
              return h('option', { value: r.tag, selected: r.tag === S.compatTag, disabled: !usable(r) }, r.tag + (r.latest ? ' (' + t('versions.latestShort') + ')' : ''));
            }));
          })),
        button('compat-run', t(rep ? 'compat.again' : 'compat.run'), act.doCompat, { off: busy() || !picked || !usable(picked) || S.unit.jobRunning })),
      picked && !picked.downloaded && para(t('compat.willDownload'), 'hint')));
  if (rep) {
    out.push(para(v.text, 'hint'), compatLines(rep, 'block', 'compat.block'), compatLines(rep, 'warn', 'compat.warn'),
      h('div', { 'class': 'folds' }, compatLines(rep, 'ok', 'compat.passed'), compatLines(rep, 'info', 'compat.info'),
        rep.raw && details('compat-raw', t('compat.raw'), pre(rep.raw))));
  } else {
    out.push(para(t('compat.intro'), 'hint'));
  }
  return h('section', { 'class': 'sec' }, out);
}

function compatLines(rep, level, label) {
  var list = rep.lines.filter(function (l) {
    return level === 'info' ? ['ok', 'warn', 'block'].indexOf(l.level) < 0 : l.level === level;
  });
  if (!list.length) return null;
  var ul = h('ul', { 'class': 'lines' }, list.map(function (l) {
    return h('li', { lang: 'en' }, h('b', { translate: 'no', 'class': level === 'block' ? 'stop-text' : level === 'warn' ? 'warn-text' : null }, l.check), h('span', null, l.detail));
  }));
  if (level === 'info' || level === 'ok') return details('compat-' + level, t(label) + ' (' + list.length + ')', ul);
  return h('div', null, h('p', { 'class': level === 'block' ? 'stop-text' : 'warn-text' }, t(label)), ul);
}

function secLogs() {
  var out = [
    h('div', { 'class': 'sec-head' },
      h('h2', { 'class': S.logsPath ? 'tone ok' : null }, S.logsPath && icon('ok'), h('span', null, t(S.logsPath ? 'logs.saved' : 'logs.title'))),
      button('save-logs', t('logs.save'), act.saveLogs, { off: !S.unit || busy() }))
  ];
  if (S.logsPath) {
    out.push(path(S.logsPath), row(button('issues', t('logs.report'), function () { openUrl(REPO + '/issues'); })));
  } else {
    out.push(para(S.unit ? t('logs.privacyText') : t('logs.needConnect'), 'hint'),
      S.unit && para(t('logs.tip'), 'hint'));
  }
  return h('section', { 'class': 'sec' }, out);
}

// ---------------------------------------------------------------- footer

function drawFoot() {
  var foot = $('foot');
  foot.textContent = '';
  foot.appendChild(h('div', { 'class': 'foot-left' },
    h('span', null, t('about.version') + ' ' + (S.version || '?')),
    h('span', { 'aria-hidden': 'true' }, '·'),
    h('span', null, t('versions.offlineTip'))));
  foot.appendChild(h('div', { 'class': 'foot-right' },
    h('button', { type: 'button', id: 'foot-about', 'class': 'link', onclick: act.openAboutDialog },
      S.appUpdate ? t('about.install') + ' (' + versionText(S.appUpdate.version) + ')' : t(S.appChecking ? 'about.checking' : 'about.updates')),
    link('foot-issues', t('logs.report'), REPO + '/issues')));
}

// ---------------------------------------------------------------- render

export function render() {
  var active = document.activeElement, id = active && $('shell').contains(active) ? active.id : '', start = null, end = null;
  if (id && active.tagName === 'INPUT' && /^(text|password)$/.test(active.type)) { start = active.selectionStart; end = active.selectionEnd; }
  var left = $('col-left'), right = $('col-right');
  var topL = left.scrollTop, topR = right.scrollTop;

  drawTopbar();
  drawStrips();
  left.textContent = '';
  add(left, S.op ? viewOp() : viewVersions());
  right.textContent = '';
  add(right, [secConnect(), secCompat(), secLogs()]);
  drawFoot();

  if (S.op && S.op.running) {
    S.op.log.scrollTop = S.op.log.scrollHeight;
    drawOpSteps();
    drawOpActions();
  }
  left.scrollTop = topL;
  right.scrollTop = topR;
  var again = id && $(id);
  if (again && again !== document.activeElement) {
    again.focus({ preventScroll: true });
    if (start !== null && again.setSelectionRange) again.setSelectionRange(start, end);
  }
}
