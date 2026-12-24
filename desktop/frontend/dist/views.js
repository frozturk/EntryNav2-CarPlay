// The screens. render() rebuilds them from the state.
import { REPO, installAction, repoUrl, sameVersion } from './lib.js';
import {
  S, VIEWS, busy, changesCar, errorTitle, findRelease, has, linkState, linkText, lostResult, newestStable, opOnScreen, releases, running, save, t,
  usable, verdict, versionText
} from './state.js';
import {
  $, add, button, check, details, errorBody, fmtDate, fmtPercent, fmtSize, guide, h, icon, link, markdown, message, openUrl, para, path, pre, row, svg, title
} from './ui.js';
import * as act from './actions.js';

// ---------------------------------------------------------------- rail

// Laptop, cable and head unit. It is built once, so that plugging in can be animated.
var wire = null;
function buildWire() {
  var cable = 'M46 44 C68 44 66 24 92 24 S112 36 128 36';
  wire = svg('svg', { viewBox: '0 0 188 62', 'aria-hidden': 'true' },
    svg('path', { 'class': 'line', d: 'M9 10h30a3 3 0 0 1 3 3v29H6V13a3 3 0 0 1 3-3zM2 48h44l-3 5H5z' }),
    svg('g', { 'class': 'pull' }, svg('path', { 'class': 'cable', d: cable }), svg('path', { 'class': 'flow', d: cable })),
    svg('path', { 'class': 'plug', d: 'M126 30h9v3h4v6h-4v3h-9z' }),
    svg('path', { 'class': 'line unit', d: 'M143 14h40a3 3 0 0 1 3 3v33a3 3 0 0 1-3 3h-40a3 3 0 0 1-3-3V17a3 3 0 0 1 3-3z' }),
    svg('path', { 'class': 'tiles', d: 'M147 21h9v8h-9zM158.500 21h9v8h-9zM170 21h9v8h-9zM147 32h9v8h-9zM158.500 32h9v8h-9zM170 32h9v8h-9z' }),
    svg('path', { 'class': 'lock', d: 'M156 32h14v10h-14zM158.500 32v-3.500a4.500 4.500 0 0 1 9 0V32' }));
  $('rail-top').appendChild(h('div', { 'class': 'brand' }, h('strong', { id: 'brand-name', translate: 'no' }), h('span', { id: 'brand-sub' })));
  $('rail-top').appendChild(h('div', { 'class': 'wiring', id: 'wiring' }, wire, h('p', null, h('strong', { id: 'wire-state' }), h('span', { id: 'wire-host' }))));
}

function drawRail() {
  if (!wire) buildWire();
  var state = linkState();
  $('brand-name').textContent = t('app.name');
  $('brand-sub').textContent = t('app.sub');
  $('wiring').className = 'wiring ' + state;
  $('wire-state').textContent = t('wire.' + state);
  $('wire-host').textContent = S.unit ? S.unit.host : '';
  $('skip').textContent = t('nav.skip');

  var nav = $('rail-nav');
  nav.setAttribute('aria-label', t('nav.label'));
  nav.textContent = '';
  add(nav, VIEWS.map(function (v) {
    return h('button', {
      type: 'button', id: 'nav-' + v, 'aria-current': S.view === v ? 'page' : null, onclick: function () { act.go(v); }
    }, icon(v), h('span', null, t('nav.' + v)));
  }));
  var end = $('rail-end');
  end.textContent = '';
  end.appendChild(h('div', { 'class': 'langs', role: 'group', 'aria-label': t('lang.label') }, [['tr', 'Türkçe'], ['en', 'English']].map(function (l) {
    return h('button', {
      type: 'button', id: 'lang-' + l[0], lang: l[0], 'aria-pressed': S.lang === l[0] ? 'true' : 'false', onclick: function () { act.setLang(l[0]); }
    }, l[1]);
  })));
}

// One line above the screen for things that matter on every screen. Only the most important one shows.
function drawStrips() {
  var root = $('strips'), kid = null;
  root.textContent = '';
  if (S.restartError) {
    kid = h('div', { 'class': 'strip stop' }, h('div', null, h('strong', null, errorTitle(S.restartError)), errorBody(S.restartError, 'restart-detail')),
      button('restart-error-close', t('common.close'), function () { S.restartError = null; render(); }));
  } else if (S.op && !opOnScreen()) {
    kid = h('div', { 'class': 'strip' }, h('span', null, opTitle(S.op).text), button('strip-op', t('op.show'), function () { act.goAndFocus(S.op.home); }));
  } else if (S.needsRestart && S.unit && !S.op) {
    kid = h('div', { 'class': 'strip warn' }, h('span', null, t('restart.pending')),
      button('strip-restart', S.restartBusy ? t('common.working') : t('restart.open'), act.askRestart, { off: busy() }));
  } else if (S.note) {
    kid = h('div', { 'class': 'strip' }, h('span', null, S.note));
  } else if (S.appUpdate && S.view !== 'about' && !S.op) {
    kid = h('div', { 'class': 'strip' }, h('span', null, t('about.available', { version: versionText(S.appUpdate.version) })),
      button('strip-update', t('op.show'), function () { act.goAndFocus('about'); }));
  }
  if (kid) root.appendChild(kid);
}

// ---------------------------------------------------------------- connection

var GUIDES = { nocable: ['cable', 4], missing: ['missing', 4], ssh: ['ssh', 4] };
var TONES = { connected: 'ok', nocable: 'warn', missing: 'warn', ssh: 'stop', refused: 'stop' };

function viewConnect() {
  var state = linkState(), text = linkText(), err = S.connectError;
  var keyChanged = state === 'refused' && err.code === 'host_key_changed';
  var news = S.unit && (S.unit.jobRunning || lostResult()); // says more than the usual line
  var out = [title(text.title, TONES[state]), !news && para(text.text, 'lead')];
  if (GUIDES[state]) out.push(guide(GUIDES[state][0], GUIDES[state][1]));
  if (keyChanged) {
    out.push(h('p', { 'class': 'strong' }, t('key.warn')),
      h('dl', { 'class': 'facts wide' }, h('dt', null, t('key.finger')), h('dd', { 'class': 'mono', translate: 'no' }, err.detail)),
      row(button('key-accept', t('key.accept'), function () { act.connect(true); }, { kind: 'danger', off: busy() }),
        button('search', t('connect.search'), act.discover, { off: busy() })));
    return out; // nothing to type here; a new search brings the form back
  } else if (state === 'refused' && err.detail) out.push(details('conn-detail', t('common.details'), pre(err.detail)));
  return out.concat(S.unit ? connectedPart() : connectForm(state));
}

function connectForm(state) {
  var authBad = S.connectError && S.connectError.code === 'auth_failed';
  var hostBad = S.formError === 'connect.ipMissing', portBad = S.formError === 'connect.portBad';
  var found = (S.discovery && S.discovery.hosts) || [];
  // While nothing answers, searching again is the next step. A typed address makes it Connect.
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
          // An emptied field may be filled by the next search again.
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

function connectedPart() {
  var u = S.unit, lost = lostResult(), out = [], next = !u.jobRunning && !(lost && lost.ok);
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
      h('dt', null, t('connect.factVer')), h('dd', null, versionText(u.installedVersion)),
      h('dt', null, t('connect.factFw')), h('dd', null, u.firmware || t('connect.unknownFw')),
      h('dt', null, t('connect.factIp')), h('dd', null, u.host)),
    u.fingerprint && details('fp', t('common.details'), [para(t('connect.factKey'), 'hint'), path(u.fingerprint)]),
    row(button('to-versions', t('connect.next'), function () { act.goAndFocus('versions'); }, { kind: next ? 'primary' : '' }),
      button('to-compat', t('connect.check'), function () { act.goAndFocus('compat'); }),
      button('disconnect', t('connect.disconnect'), act.disconnect, { off: busy(), kind: 'quiet' })));
  return out;
}

function connectFirst(text) {
  return [para(text, 'strong'), row(button('need-connect', t('common.goConnect'), function () { act.goAndFocus('connect'); }, { kind: 'primary' }))];
}

// ---------------------------------------------------------------- compatibility

function viewCompat() {
  var rep = S.reports[S.compatTag], v = rep && verdict(S.compatTag), picked = findRelease(S.compatTag);
  var out = [title(v ? v.title : t('compat.title'), v && v.tone), para(v ? v.text : t('compat.intro'), 'lead')];
  if (!S.unit) return out.concat(connectFirst(t('compat.needConnect')));
  if (!releases().length) {
    return out.concat(S.listLoading ? para(t('versions.loading'))
      : [para(t('compat.noRelease')), row(button('compat-to-versions', t('nav.versions'), function () { act.goAndFocus('versions'); }, { kind: 'primary' }))]);
  }
  if (rep) {
    out.push(lines(rep, 'block', 'compat.block'), lines(rep, 'warn', 'compat.warn'));
    if (v.ok) {
      out.push(row(button('compat-install', t('compat.toInstall'), function () {
        S.channels[picked.channel] = true;
        act.goAndFocus('versions');
      }, { kind: 'primary' })));
    }
    out.push(h('div', { 'class': 'folds' }, lines(rep, 'info', 'compat.info'), lines(rep, 'ok', 'compat.passed'),
      rep.raw && details('compat-raw', t('compat.raw'), pre(rep.raw))));
  }
  out.push(h('div', { 'class': 'field' + (rep ? ' apart' : '') }, h('label', { 'for': 'compat-tag' }, t('compat.version')),
    h('div', { 'class': 'join' },
      h('select', { id: 'compat-tag', name: 'version', onchange: function (e) { S.compatTag = e.target.value; render(); } },
        ['stable', 'beta', 'prerelease'].map(function (c) {
          var list = releases().filter(function (r) { return r.channel === c; });
          return list.length > 0 && h('optgroup', { label: t('channel.' + c) }, list.map(function (r) {
            return h('option', { value: r.tag, selected: r.tag === S.compatTag, disabled: !usable(r) }, r.tag + (r.latest ? ' (' + t('versions.latestShort') + ')' : ''));
          }));
        })),
      button('compat-run', t(rep ? 'compat.again' : 'compat.run'), act.doCompat, { kind: rep ? '' : 'primary', off: busy() || !picked || !usable(picked) || S.unit.jobRunning })),
    picked && !picked.downloaded && para(t('compat.willDownload'), 'hint')));
  return out;
}

function lines(rep, level, label) {
  var list = rep.lines.filter(function (l) {
    return level === 'info' ? ['ok', 'warn', 'block'].indexOf(l.level) < 0 : l.level === level;
  });
  if (!list.length) return null;
  var ul = h('ul', { 'class': 'lines' }, list.map(function (l) {
    return h('li', { lang: 'en' }, h('b', { translate: 'no' }, l.check), h('span', null, l.detail));
  }));
  if (level === 'info' || level === 'ok') return details('compat-' + level, t(label) + ' (' + list.length + ')', ul);
  return h('section', null, h('h2', { 'class': level === 'block' ? 'stop-text' : 'warn-text' }, t(label)), ul);
}

// ---------------------------------------------------------------- versions

function viewVersions() {
  var none = !releases().length;
  var out = [title(t('versions.title')), para(t('versions.offlineTip'), 'lead')];
  if (!S.unit) {
    out.push(h('p', null, t('versions.needConnect') + ' ', button('need-connect', t('common.goConnect'), function () { act.goAndFocus('connect'); }, { kind: 'quiet' })));
  }
  if (S.list && S.list.offline) out.push(message('info', para(t('versions.offline'))));
  if (S.listError) {
    out.push(message('stop', [h('p', { 'class': 'strong' }, errorTitle(S.listError)), errorBody(S.listError, 'list-detail'),
      row(button('list-retry', t('common.retry'), act.loadReleases, { off: S.listLoading, kind: none ? 'primary' : '' }))]));
  }
  out.push(h('div', { 'class': 'filterbar' },
    h('fieldset', null, h('legend', null, t('versions.filter')), ['stable', 'beta', 'prerelease'].map(function (c) {
      return check('ch-' + c, t('channel.' + c), S.channels[c], function (on) { S.channels[c] = on; render(); });
    })),
    !S.listError && button('reload', t('versions.reload'), act.loadReleases, { off: S.listLoading || running(), kind: 'quiet' })));
  if (S.channels.beta || S.channels.prerelease) out.push(message('warn', para(t('versions.preWarn'))));

  var shown = releases().filter(function (r) { return S.channels[r.channel]; });
  if (S.listLoading && none) out.push(para(t('versions.loading'), 'soft'));
  else if (shown.length) out.push(h('ul', { 'class': 'releases' }, shown.map(releaseItem)));
  else if (!S.listError) out.push(para(t(none ? 'versions.noneAtAll' : 'versions.empty'), 'soft'));

  if (S.unit && S.unit.installedVersion) {
    out.push(h('section', { 'class': 'apart' }, h('h2', null, t('remove.section')),
      S.unit.hasBackup ? [
        para(t('remove.text')),
        check('keep-settings', t('remove.keep'), S.keepSettings, function (on) { S.keepSettings = on; }, busy()),
        row(button('remove', t('remove.button'), act.askUninstall, { kind: 'danger-line', off: busy() || S.unit.jobRunning }))
      ] : para(t('remove.noBackup'))));
  }
  return out;
}

function releaseItem(r) {
  var installed = S.unit ? S.unit.installedVersion : '', key = 'rel-' + r.tag, best = r === newestStable();
  var isInstalled = installed && installed !== '?' && sameVersion(r.tag, installed);
  var blocked = S.reports[r.tag] && !verdict(r.tag).ok, noNet = !usable(r), action = installAction(r.tag, installed);
  function named(label) { return label + ': ' + r.tag; }
  // Only the newest stable version gets the primary button.
  return h('li', null,
    h('div', { 'class': 'release-text' },
      h('h2', { translate: 'no' }, r.tag),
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

// ---------------------------------------------------------------- logs

function viewLogs() {
  var privacy = h('section', null, h('h2', null, t('logs.privacy')), para(t('logs.privacyText')));
  return [
    title(t(S.logsPath ? 'logs.saved' : 'logs.title'), S.logsPath && 'ok'),
    S.logsPath ? path(S.logsPath) : para(t('logs.intro'), 'lead'),
    S.logsPath ? privacy : para(t('logs.tip')),
    S.unit ? row(
      S.logsPath && button('issues', t('logs.report'), function () { openUrl(REPO + '/issues'); }, { kind: 'primary' }),
      button('save-logs', t('logs.save'), act.saveLogs, { kind: S.logsPath ? '' : 'primary', off: busy() })) : connectFirst(t('logs.needConnect')),
    !S.logsPath && [h('section', null, h('h2', null, t('logs.inside')), h('ul', { 'class': 'plain' }, h('li', null, t('logs.in1')), h('li', null, t('logs.in2')))),
      privacy, h('p', null, link('issues', t('logs.report'), REPO + '/issues'))]
  ];
}

// ---------------------------------------------------------------- about

function viewAbout() {
  var u = S.appUpdate;
  return [
    title(u ? t('about.available', { version: versionText(u.version) }) : t('about.title')),
    !u && para(t('about.text'), 'lead'),
    h('dl', { 'class': 'facts' }, h('dt', null, t('about.version')), h('dd', null, S.version || '?')),
    h('section', null,
      h('h2', null, t('about.updates')),
      S.appError && message('stop', [h('p', { 'class': 'strong' }, errorTitle(S.appError)), errorBody(S.appError, 'app-detail')]),
      !u && S.appChecked && !S.appError && para(t('about.current')),
      u && u.prerelease && h('p', { 'class': 'warn-text' }, t('versions.pre')),
      u && u.notes && details('app-notes', t('versions.notes'), markdown(u.notes), true),
      check('app-pre', t('about.pre'), S.appPre, function (on) {
        S.appPre = on;
        save('appPrerelease', on ? '1' : '0');
        act.checkAppUpdate(false);
      }, running()),
      row(u && button('app-install', t('about.install'), act.installAppUpdate, { kind: 'primary', off: busy() || S.appChecking }),
        button('app-check', t(S.appChecking ? 'about.checking' : 'about.check'), function () { act.checkAppUpdate(false); }, { off: S.appChecking || running() }))),
    h('section', { 'class': 'apart' }, para(t('about.disclaimer'), 'hint'), h('p', null, link('repo', t('common.openRepo'), REPO)))
  ];
}

// ---------------------------------------------------------------- operation

// The heading of an operation, also used for the strip on other screens.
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
    var toLogs = code === 'install_failed' && S.unit;
    return out.concat(errorBody(op.error, 'op-detail'), row(
      gone && button('op-goconnect', t('common.goConnect'), function () { S.op = null; act.goAndFocus('connect'); }, { kind: 'primary' }),
      toLogs && button('op-logs', t('op.toLogs'), function () { S.op = null; act.goAndFocus('logs'); }, { kind: 'primary' }),
      !gone && op.again && button('op-again', t('common.retry'), op.again, { kind: 'primary', off: busy() }),
      button('op-close', t(op.home === 'versions' ? 'op.backToVersions' : 'common.close'), act.closeOp, { kind: gone || toLogs || op.again ? '' : 'primary' })),
      op.steps.length > 1 && h('ol', { 'class': 'steps' }, stepList(op)), log);
  }
  if (op.kind === 'appupdate') return out;
  var ask = op.result.needsRestart && S.needsRestart && S.unit;
  return out.concat(
    ask && [h('h2', null, t('restart.title')), para(t('restart.text') + ' ' + t('restart.black')), para(t('restart.park'))],
    row(ask && button('op-restart', S.restartBusy ? t('common.working') : t('restart.now'), act.doRestart, { kind: 'primary', off: busy() }),
      button('op-close', ask ? t('restart.later') : t('op.backToVersions'), act.closeOp, { kind: ask ? '' : 'primary', off: S.restartBusy })),
    h('div', { 'class': 'folds' }, op.result.backupPath && h('div', null, para(t('op.backup'), 'soft'), path(op.result.backupPath)), log));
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
  // Keep the same bar while only the number changes, so that it does not flicker.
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

// ---------------------------------------------------------------- render

var DRAW = { connect: viewConnect, compat: viewCompat, versions: viewVersions, logs: viewLogs, about: viewAbout };

// Rebuilds the page from the state and keeps focus, text selection and scroll position.
export function render() {
  var active = document.activeElement, id = active && $('shell').contains(active) ? active.id : '', start = null, end = null;
  if (id && active.tagName === 'INPUT' && /^(text|password)$/.test(active.type)) { start = active.selectionStart; end = active.selectionEnd; }
  var top = $('main').scrollTop, view = $('view');
  drawRail();
  drawStrips();
  view.textContent = '';
  add(view, opOnScreen() ? viewOp() : DRAW[S.view]());
  if (opOnScreen() && S.op.running) {
    S.op.log.scrollTop = S.op.log.scrollHeight;
    drawOpSteps();
    drawOpActions();
  }
  $('main').scrollTop = top;
  var again = id && $(id);
  if (again && again !== document.activeElement) {
    again.focus({ preventScroll: true });
    if (start !== null && again.setSelectionRange) again.setSelectionRange(start, end);
  }
}
