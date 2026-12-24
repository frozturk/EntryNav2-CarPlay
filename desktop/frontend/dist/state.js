// The state of the whole app and the text lookup. Views read it, actions change it.
import { I18N } from './i18n.js';
import { sameVersion } from './lib.js';

export var VIEWS = ['connect', 'compat', 'versions', 'logs', 'about'];

export var S = {
  lang: 'en', view: 'connect', version: '',
  discovery: null, discovering: false,
  host: '', hostTyped: false, port: '22', password: '', defaultPassword: '', passwordTyped: false, showPassword: false,
  connecting: false, connectError: null, formError: null,
  unit: null, lost: null, restarting: false, needsRestart: false, restartBusy: false, restartError: null,
  list: null, listLoading: false, listError: null,
  channels: { stable: true, beta: false, prerelease: false },
  compatTag: '', reports: {},
  op: null, note: '', logsPath: '', keepSettings: true,
  appPre: false, appUpdate: null, appError: null, appChecking: false, appChecked: false,
  open: {} // which <details> are open, by id
};

export function load(key) { try { return localStorage.getItem(key); } catch (e) { return null; } }
export function save(key, value) { try { localStorage.setItem(key, value); } catch (e) { /* not important */ } }

export function has(key) { return Object.prototype.hasOwnProperty.call(I18N[S.lang], key); }
export function t(key, args) {
  var s = has(key) ? I18N[S.lang][key] : key;
  return s.replace(/\{(\w+)\}/g, function (all, name) {
    return args && args[name] !== undefined ? String(args[name]) : all;
  });
}

export function running() { return !!(S.op && S.op.running); }
export function busy() { return running() || S.connecting || S.restartBusy; }

// The running or finished operation takes the place of the view it was started from.
export function opOnScreen() { return !!S.op && S.op.home === S.view; }

// True when a job may still be running in the car.
export function changesCar(op) { return op.locked && !/^The job did not start/.test(op.error ? op.error.detail : ''); }

export function releases() { return S.list ? S.list.releases : []; }
export function findRelease(tag) { return releases().filter(function (r) { return r.tag === tag; })[0] || null; }
export function usable(r) { return r.downloaded || !(S.list && S.list.offline); }
export function newestStable() {
  var all = releases();
  return all.filter(function (r) { return r.latest; })[0] || all.filter(function (r) { return r.channel === 'stable'; })[0] || null;
}
export function defaultTag() {
  var newest = newestStable();
  if (newest && usable(newest)) return newest.tag;
  var all = releases().filter(usable);
  var pick = all.filter(function (r) { return r.channel === 'stable'; })[0] || all[0];
  return pick ? pick.tag : '';
}

export function versionText(v) {
  if (!v) return t('connect.none');
  if (v === '?') return t('connect.unknownVer');
  return /^\d/.test(v) ? 'v' + v : v;
}

// Where the connection stands. The rail drawing and the connection view both use it.
export function linkState() {
  if (S.unit) return 'connected';
  if (S.connecting) return 'connecting';
  if (S.connectError) {
    return { no_cable: 'nocable', unit_not_found: 'missing', ssh_closed: 'ssh' }[S.connectError.code] || 'refused';
  }
  if (S.discovering) return 'searching';
  if (S.restarting) return 'restarting';
  if (!S.discovery) return 'idle';
  var hosts = S.discovery.hosts;
  if (!hosts.length) return S.discovery.hasLinkLocal ? 'missing' : 'nocable';
  var picked = hosts.filter(function (f) { return f.host === S.host.trim(); })[0];
  if (picked ? !picked.sshOpen : hosts.every(function (f) { return !f.sshOpen; })) return 'ssh';
  return 'found';
}

export function errorTitle(e) { return t('err.' + e.code + '.title'); }

export function linkText() {
  var state = linkState();
  switch (state) {
    case 'connected': return { title: t('connect.done'), text: t('connect.doneText') };
    case 'connecting': return { title: t('connect.connecting'), text: t('connect.connectingText') };
    case 'searching': return { title: t('connect.searching'), text: t('connect.searchingText') };
    case 'restarting': return { title: t('restart.doingTitle'), text: t('restart.doingText') };
    case 'nocable': return { title: t('cable.title'), text: t('cable.text') };
    case 'missing': return { title: t('missing.title'), text: t('missing.text') };
    case 'ssh': return { title: t('ssh.title'), text: t('ssh.text') };
    case 'found': return { title: t('connect.found'), text: t('connect.foundText') };
    case 'refused':
      if (S.connectError.code === 'auth_failed') return { title: t('auth.title'), text: t('auth.text') };
      if (S.connectError.code === 'host_key_changed') return { title: t('key.title'), text: t('key.text') };
      return { title: errorTitle(S.connectError), text: t('err.' + S.connectError.code + '.text') };
  }
  return { title: t('connect.start'), text: t('connect.startText') };
}

// After the connection was lost during a change: what did the head unit end up with?
export function lostResult() {
  if (!S.lost || !S.unit || S.unit.jobRunning) return null;
  var v = S.unit.installedVersion;
  if (S.lost.kind === 'install' && v && sameVersion(v, S.lost.tag)) return { ok: true, title: t('lost.okTitle', { version: versionText(v) }), text: t('lost.okText') };
  if (S.lost.kind === 'uninstall' && !v) return { ok: true, title: t('lost.goneTitle'), text: t('lost.goneText') };
  return { ok: false, title: t('lost.noTitle'), text: t('lost.noText', { version: versionText(v) }) };
}

export function verdict(tag) {
  var r = S.reports[tag], blocks = r.lines.some(function (l) { return l.level === 'block'; });
  if (r.compatible && !blocks) {
    var warn = r.lines.some(function (l) { return l.level === 'warn'; });
    return { ok: true, tone: warn ? 'warn' : 'ok', title: t(warn ? 'compat.okWarn' : 'compat.ok'), text: t(warn ? 'compat.okWarnText' : 'compat.okText', { tag: tag }) };
  }
  return { ok: false, tone: 'stop', title: t(blocks ? 'compat.no' : 'compat.unclear'), text: t(blocks ? 'compat.noText' : 'compat.unclearText', { tag: tag }) };
}
