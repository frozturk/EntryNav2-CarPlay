// Everything that talks to the backend.
import { parseError, installAction } from './lib.js';
import {
  S, VIEWS, busy, changesCar, defaultTag, errorTitle, findRelease, has, linkText, lostResult, running, save, t, verdict, versionText
} from './state.js';
import { $, h, openDialog, para, say } from './ui.js';
import { drawOpActions, drawOpSteps, render } from './views.js';

function app() { return window.go.main.App; }

var STEPS = {
  download: ['download'],
  compat: ['download', 'upload', 'compat'],
  install: ['download', 'upload', 'compat', 'dryrun', 'backup', 'install', 'restore', 'verify'],
  uninstall: ['backup', 'install'],
  logs: ['logs'],
  appupdate: ['appupdate']
};
// The view each operation belongs to.
var HOME = { download: 'versions', install: 'versions', uninstall: 'versions', compat: 'compat', logs: 'logs', appupdate: 'about' };
// The job in the car starts with the backup. From then on it cannot be cancelled.
var LOCKING = ['backup', 'install', 'restore', 'verify'];

// ---------------------------------------------------------------- moving around

export function go(view) {
  if (VIEWS.indexOf(view) < 0) return;
  S.view = view;
  S.note = '';
  render();
  $('main').scrollTop = 0;
}
export function goAndFocus(view) {
  go(view);
  focusTitle();
}
function focusTitle() { if ($('title')) $('title').focus({ preventScroll: true }); }

export function setLang(lang) {
  save('lang', lang);
  S.lang = lang;
  document.documentElement.lang = lang;
  render();
}

// ---------------------------------------------------------------- connection

export function discover() {
  if (S.discovering || busy() || S.unit) return;
  S.discovering = true;
  S.restarting = false;
  S.connectError = null;
  render();
  say(t('connect.searching'));
  app().Discover().then(function (d) {
    S.discovery = { hasLinkLocal: !!(d && d.hasLinkLocal), hosts: (d && d.hosts) || [] };
    if (S.discovery.hosts.length && !S.hostTyped) S.host = S.discovery.hosts[0].host;
  }, function (e) {
    S.discovery = null;
    S.connectError = parseError(e);
  }).then(function () {
    S.discovering = false;
    render();
    if (!S.unit && !S.connecting) say(linkText().title);
  });
}

export function connect(acceptNewHostKey) {
  if (busy() || S.unit) return;
  var host = S.host.trim(), port = Number(S.port);
  S.formError = !host ? 'connect.ipMissing' : !(Number.isInteger(port) && port > 0 && port < 65536) ? 'connect.portBad' : null;
  if (S.view !== 'connect') S.view = 'connect';
  if (S.formError) {
    if (host) S.open.adv = true;
    render();
    say(t(S.formError));
    $(host ? 'port' : 'host').focus();
    return;
  }
  S.connecting = true;
  S.connectError = null;
  render();
  say(t('connect.connecting'));
  app().Connect({ host: host, port: port, password: S.password, acceptNewHostKey: acceptNewHostKey === true })
    .then(function (info) {
      S.unit = info;
      S.reports = {};
      S.restarting = false;
      if (S.lost) S.op = null;
    }, function (e) { S.connectError = parseError(e); })
    .then(function () {
      S.connecting = false;
      render();
      $('main').scrollTop = 0;
      say(linkText().title);
      if (S.view === 'connect') {
        if (S.connectError && S.connectError.code === 'auth_failed') $('password').focus({ preventScroll: true });
        else focusTitle();
      }
      watchJob();
    });
}

function dropUnit() {
  S.unit = null;
  S.discovery = null; // old by now
  S.reports = {};
  S.logsPath = '';
}

export function disconnect() {
  if (busy()) return;
  S.connecting = true; // blocks other steps until the backend is done
  app().Disconnect().catch(function () {}).then(function () {
    S.connecting = false;
    dropUnit();
    S.lost = null;
    S.needsRestart = false;
    render();
    focusTitle();
    say(t('wire.idle'));
  });
}

var refreshing = false;
export function refreshUnit() {
  if (!S.unit || refreshing || busy()) return Promise.resolve();
  refreshing = true;
  return app().UnitInfo().then(function (info) { if (S.unit) S.unit = info; }, function (e) {
    var code = parseError(e).code;
    if (code === 'connection_lost' || code === 'not_connected') dropUnit();
  }).then(function () { refreshing = false; render(); });
}

// While another job runs in the car, ask again every few seconds.
var jobTimer = 0;
export function watchJob() {
  clearTimeout(jobTimer);
  if (!S.unit || !S.unit.jobRunning) return;
  jobTimer = setTimeout(function () {
    refreshUnit().then(function () {
      if (S.unit && !S.unit.jobRunning) say(lostResult() ? lostResult().title : t('wire.connected'));
      watchJob();
    });
  }, 5000);
}

// ---------------------------------------------------------------- list of versions

export function loadReleases() {
  if (S.listLoading) return Promise.resolve();
  S.listLoading = true;
  S.listError = null;
  render();
  return app().Releases().then(setReleases, function (e) { S.listError = parseError(e); }).then(function () {
    S.listLoading = false;
    render();
  });
}
function setReleases(l) {
  S.list = { offline: !!(l && l.offline), releases: (l && l.releases) || [] };
  if (!findRelease(S.compatTag)) S.compatTag = defaultTag();
}
// Updates the "downloaded" marks without showing a loading state.
function quietReleases() {
  app().Releases().then(function (l) { if (l && l.releases) { setReleases(l); render(); } }, function () {});
}

// ---------------------------------------------------------------- long operations

// Runs one long operation. call() returns the promise of the backend method.
function runOp(kind, tag, call, onDone) {
  if (busy()) return;
  var op = {
    kind: kind, tag: tag, home: HOME[kind], running: true, locked: false, cancelling: false, error: null, result: null,
    steps: STEPS[kind].map(function (id) { return { id: id, state: 'wait', percent: -1 }; }),
    log: h('pre', { 'class': 'log', tabindex: '0', lang: 'en', 'aria-label': t('op.log') }), lines: 0,
    scroll: $('main').scrollTop,
    // An installation needs the ticked boxes again, so it has no short way back.
    again: kind === 'install' || kind === 'uninstall' ? null : function () { S.op = null; runOp(kind, tag, call, onDone); }
  };
  S.op = op;
  S.note = '';
  S.view = op.home;
  render();
  $('main').scrollTop = 0;
  focusTitle();
  say(t('op.' + kind, { tag: tag }));
  call().then(function (result) {
    op.running = false;
    op.result = result || {};
    op.steps.forEach(function (s) { s.state = 'done'; });
    onDone(op, op.result);
  }, function (e) {
    op.running = false;
    op.error = parseError(e);
    op.steps.forEach(function (s) { if (s.state === 'running') s.state = 'failed'; });
    failed(op);
  }).then(function () {
    var here = S.view === op.home;
    render();
    if (here) {
      $('main').scrollTop = S.op ? 0 : op.scroll;
      focusTitle();
    }
    if (kind !== 'logs' && kind !== 'appupdate') quietReleases();
    // After a failure the car may be in a new state, or still be working.
    if (op.error && op.locked) refreshUnit().then(watchJob);
  });
}

function failed(op) {
  var code = op.error.code, inCar = changesCar(op);
  if (code === 'cancelled') {
    S.op = null;
    S.note = t('op.cancelled');
    say(S.note);
    return;
  }
  if (code === 'connection_lost' || code === 'not_connected') dropUnit();
  if (inCar && (code === 'connection_lost' || code === 'job_running')) S.lost = { kind: op.kind, tag: op.tag };
  say(code === 'connection_lost' && inCar ? t('lost.title') + '. ' + t('lost.text') : errorTitle(op.error));
}

export function closeOp() {
  if (running()) return;
  S.op = null;
  render();
  focusTitle();
}

export function cancelOp() {
  var op = S.op;
  if (!op || op.cancelling || op.locked) return;
  op.cancelling = true;
  drawOpActions();
  app().Cancel().catch(function () {});
}

export function onProgress(p) {
  var op = S.op;
  if (!op || !op.running || !p || typeof p.step !== 'string') return;
  var i = op.steps.findIndex(function (s) { return s.id === p.step; });
  if (i < 0) { op.steps.push({ id: p.step, state: 'wait', percent: -1 }); i = op.steps.length - 1; }
  var step = op.steps[i], before = step.state;
  step.state = p.state === 'done' || p.state === 'failed' ? p.state : 'running';
  step.percent = typeof p.percent === 'number' ? Math.min(100, p.percent) : -1;
  // A step that was skipped, such as a download that is already there, sends no event.
  for (var k = 0; k < i; k++) if (op.steps[k].state !== 'failed') op.steps[k].state = 'done';
  if (LOCKING.indexOf(p.step) >= 0 && !op.locked && (op.kind === 'install' || op.kind === 'uninstall')) {
    op.locked = true;
    op.cancelling = false;
    drawOpActions();
    say(t('op.locked'));
  } else if (step.state === 'running' && before !== 'running') say(has('step.' + step.id) ? t('step.' + step.id) : step.id);
  drawOpSteps();
}

export function onLog(line) {
  var op = S.op;
  if (!op || !op.running) return;
  var el = op.log, atEnd = el.scrollHeight - el.scrollTop - el.clientHeight < 30;
  el.appendChild(document.createTextNode(String(line).replace(/\n$/, '') + '\n'));
  if (++op.lines > 3000) { el.removeChild(el.firstChild); op.lines--; }
  if (atEnd) el.scrollTop = el.scrollHeight;
}

export function doDownload(tag) {
  runOp('download', tag, function () { return app().Download(tag); }, function () {
    var r = findRelease(tag);
    if (r) r.downloaded = true;
    S.op = null;
    say(t('op.downloadDone', { tag: tag }));
  });
}

export function doCompat() {
  var tag = S.compatTag;
  if (!S.unit || !tag || busy()) return;
  delete S.reports[tag];
  runOp('compat', tag, function () { return app().CheckCompat(tag); }, function (op, r) {
    S.reports[tag] = { compatible: r.compatible === true, lines: r.lines || [], raw: r.raw || '' };
    S.op = null;
    say(verdict(tag).title);
  });
}

function finishedChange(op, result) {
  if (result.needsRestart) S.needsRestart = true;
  S.reports = {};
  say(t(op.kind === 'install' ? 'op.installDone' : 'op.uninstallDone', { tag: op.tag }));
  refreshUnit();
}

export function askInstall(r) {
  if (busy() || !S.unit) return;
  var installed = S.unit.installedVersion;
  openDialog({
    title: t('install.title', { tag: r.tag }),
    body: [
      r.channel !== 'stable' && h('p', { 'class': 'warn-text' }, t('install.pre')),
      para(t('install.text')),
      installed && para(t('install.replace', { from: versionText(installed) }))
    ],
    checks: [t('install.parked'), t('install.power')],
    confirm: t('act.' + installAction(r.tag, installed)),
    onConfirm: function () { runOp('install', r.tag, function () { return app().Install(r.tag); }, finishedChange); }
  });
}

export function askUninstall() {
  if (busy() || !S.unit) return;
  var keep = S.keepSettings;
  openDialog({
    title: t('remove.title'),
    body: [para(t('remove.text')), h('p', { 'class': keep ? null : 'warn-text' }, t(keep ? 'remove.dialogKeep' : 'remove.dialogDrop'))],
    checks: [t('install.parked'), t('install.power')],
    confirm: t('remove.confirm'), danger: true,
    onConfirm: function () { runOp('uninstall', '', function () { return app().Uninstall(keep); }, finishedChange); }
  });
}

export function saveLogs() {
  if (!S.unit || busy()) return;
  S.logsPath = '';
  runOp('logs', '', function () { return app().SaveLogs(); }, function (op, path) {
    S.op = null;
    S.logsPath = typeof path === 'string' ? path : '';
    say(S.logsPath ? t('logs.saved') : t('err.cancelled.title'));
  });
}

// ---------------------------------------------------------------- restart

export function askRestart() {
  openDialog({
    title: t('restart.title'),
    body: [para(t('restart.text')), para(t('restart.black')), para(t('restart.park'))],
    confirm: t('restart.now'), cancel: t('restart.later'),
    onConfirm: doRestart
  });
}

export function doRestart() {
  if (busy() || !S.unit) return;
  S.restartBusy = true;
  S.restartError = null;
  render();
  app().Restart().then(function () { return null; }, parseError).then(function (e) {
    S.restartBusy = false;
    // The connection may drop before the answer arrives: that is the restart itself.
    if (e && e.code !== 'connection_lost') {
      S.restartError = e;
      say(errorTitle(e));
      render();
      return;
    }
    S.needsRestart = false;
    S.restarting = true;
    S.lost = null;
    S.op = null;
    dropUnit();
    goAndFocus('connect');
    say(t('restart.doingTitle') + '. ' + t('restart.doingText'));
    app().Disconnect().catch(function () {});
  });
}

// ---------------------------------------------------------------- update of this app

var updateAsk = 0;
export function checkAppUpdate(silent) {
  var ask = ++updateAsk;
  S.appError = null;
  S.appChecking = true;
  render();
  app().CheckAppUpdate(S.appPre).then(function (u) {
    if (ask !== updateAsk) return;
    S.appUpdate = u && u.available ? u : null;
    S.appChecked = true;
    if (!silent) say(S.appUpdate ? t('about.available', { version: versionText(u.version) }) : t('about.current'));
  }, function (e) {
    if (ask !== updateAsk || silent) return;
    S.appError = parseError(e);
    say(errorTitle(S.appError));
  }).then(function () {
    if (ask !== updateAsk) return;
    S.appChecking = false;
    render();
  });
}

export function installAppUpdate() {
  if (!S.appUpdate) return;
  runOp('appupdate', '', function () { return app().InstallAppUpdate(); }, function () { say(t('op.appupdateDone')); });
}

