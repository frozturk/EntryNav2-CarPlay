// Entry point: waits for the backend, then starts the app.
import { I18N } from './i18n.js';
import { S, load, t } from './state.js';
import { $ } from './ui.js';
import { checkAppUpdate, discover, loadReleases, onLog, onProgress } from './actions.js';
import { render } from './views.js';

function start() {
  var app = window.go.main.App;
  window.runtime.EventsOn('progress', onProgress);
  window.runtime.EventsOn('log', onLog);
  S.appPre = load('appPrerelease') === '1';
  render();
  app.Version().then(function (v) { S.version = String(v); render(); }, function () {});
  app.DefaultPassword().then(function (p) {
    S.defaultPassword = String(p);
    if (!S.passwordTyped) S.password = S.defaultPassword;
    render();
  }, function () {});
  discover();
  loadReleases();
  checkAppUpdate(true);
}

function bound() { return !!(window.go && window.go.main && window.go.main.App && window.runtime && window.runtime.EventsOn); }

// Signs of the real app. Wails adds its scripts to <head> before this file runs, so they are always there in time.
function insideWails() {
  var chromeHost = window.chrome && window.chrome.webview, webkitHost = window.webkit && window.webkit.messageHandlers;
  return !!(window.WailsInvoke || window.wails || window.go || chromeHost || (webkitHost && webkitHost.external) ||
    !/^(https?|file):$/.test(location.protocol) || /^wails(\.localhost)?$/.test(location.hostname));
}

function fatal() { $('view').textContent = t('common.fatal'); }

function boot(tries) {
  if (bound()) { start(); return; }
  if (insideWails()) {
    // Never fall back to the mock here.
    if (tries > 0) setTimeout(function () { boot(tries - 1); }, 100); else fatal();
    return;
  }
  var s = document.createElement('script');
  s.src = 'mock.js';
  s.onload = function () { if (bound()) start(); else fatal(); };
  s.onerror = fatal;
  document.head.appendChild(s);
}

var saved = load('lang');
S.lang = Object.prototype.hasOwnProperty.call(I18N, saved) ? saved : /^tr\b/i.test(navigator.language || '') ? 'tr' : 'en';
document.documentElement.lang = S.lang;
boot(30);
