// Fake backend for a plain browser, so every screen can be seen without a car.
// app.js loads it only when the page does not run inside the real app.
// Use ?mock=ok|nocable|sshclosed|badpass|hostkey|blocked|updatefail|connlost|offline|appupdate
// and optionally &speed=0.2 to make the steps faster, &missing=1 for "cable is there, no head unit".
// Nothing happens inside the real app, even if this file were loaded there.
if (!window.go && !window.WailsInvoke && !window.wails) install();

function install() {

  var query = new URLSearchParams(location.search);
  var mode = query.get('mock') || 'ok', speed = Number(query.get('speed') || 1);
  var REPO = 'https://github.com/oguzkarcan/EntryNav2-CarPlay';
  var handlers = {}, cancelled = false, connected = false, installed = '0.4.1', lostOnce = false, jobUntil = 0;

  function wait(ms) { return new Promise(function (ok) { setTimeout(ok, ms * speed); }); }
  function fail(text) { return Promise.reject(new Error(text)); }
  function emit(name, data) { (handlers[name] || []).forEach(function (f) { f(data); }); }

  var notes = '## What is new\n\n- **Phone calls**: better echo cancellation in **Car speakers** mode.\n' +
    '- **Navigation (#34)**: the distance to the next turn is right.\n- Repeats a held `iDrive` tilt.\n\n' +
    '## Install\n\nSee [First install](' + REPO + '#first-install). [This link](https://example.com/) is not opened.\n\n' +
    '> The screen can stay black for about three minutes.\n\n| Display | Works |\n|---|---|\n| 6.5" | yes |\n| 10.25" | yes |\n\n' +
    '<img src=x onerror="document.title=1"><script>document.title=2</scr' + 'ipt>\n\n```sh\nsh install.sh --mode safe\n```';

  function rel(tag, channel, date, size, latest, downloaded) {
    return { tag: tag, name: tag, channel: channel, publishedAt: date, notes: notes, url: REPO + '/releases/tag/' + tag, size: size, latest: latest, downloaded: downloaded };
  }
  var list = [
    rel('v0.4.3-beta.1', 'beta', '2026-12-24T08:22:28Z', 3512000, false, false),
    rel('v0.4.2', 'stable', '2026-12-21T11:34:28Z', 3460000, true, mode === 'offline'),
    rel('v0.4.2-beta.6', 'beta', '2026-12-18T23:51:35Z', 3448000, false, false),
    rel('v0.4.1', 'stable', '2026-12-16T16:38:21Z', 3390000, false, false),
    rel('speaker-test-1', 'prerelease', '2026-12-15T19:15:49Z', 912000, false, false),
    rel('v0.4.0', 'stable', '2026-12-16T08:30:47Z', 3300000, false, false)
  ];

  function info() {
    return {
      host: '169.254.1.0', fingerprint: 'SHA256:uN3xT0p7QmH4Zk1rVb8sWc2yLd9eJf6gAa5iKoPqRsT', firmware: '202402191339',
      installedVersion: installed, hasBackup: installed !== '', jobRunning: Date.now() < jobUntil
    };
  }

  // Runs steps one after another. A step is [name, seconds, log line].
  function run(steps) {
    cancelled = false;
    return steps.reduce(function (before, s) {
      return before.then(function () {
        var i = 0, ticks = Math.max(2, Math.round(s[1] * 8));
        emit('progress', { step: s[0], state: 'running', percent: s[0] === 'download' || s[0] === 'upload' ? 0 : -1 });
        if (s[2]) emit('log', s[2]);
        return (function tick() {
          if (cancelled) return fail('cancelled');
          if (i++ >= ticks) { emit('progress', { step: s[0], state: 'done', percent: 100 }); return Promise.resolve(); }
          if (s[0] === 'download' || s[0] === 'upload') emit('progress', { step: s[0], state: 'running', percent: Math.round(i / ticks * 100) });
          return wait(125).then(tick);
        })();
      });
    }, Promise.resolve());
  }
  function fetchSteps(tag) {
    var r = list.filter(function (x) { return x.tag === tag; })[0];
    if (r.downloaded) return [];
    return [['download', 1.500, 'GET entrynav2-carplay-' + tag + '-armhf.tar.gz']];
  }
  function got(tag) { list.forEach(function (x) { if (x.tag === tag) x.downloaded = true; }); }

  var okLines = [
    ['ok', 'config', 'carplay.conf parsed, 14 keys'], ['info', 'mfi', 'disabled (default off)'], ['ok', 'libasound', 'libasound.so.2 (10/10 symbols)'],
    ['ok', 'alps', 'pid=101 slot=5'], ['ok', 'tap', '/dev/net/tun openable'], ['ok', 'video', 'ivi-shell, 800x480'], ['info', 'bt_backend', 'ALPS SPP available'],
    ['warn', 'ap', 'no Wi-Fi hotspot found; wireless CarPlay is not available in this head unit']
  ];
  function report() {
    var l = okLines.slice();
    if (mode === 'blocked') {
      l.push(['block', 'hmi_abi', 'missing symbol(s): _ZN4rhmi11PluginHost8registerEPNS_6PluginE']);
      l.push(['block', 'usbfs', '/dev/bus/usb is not there']);
    }
    return {
      compatible: mode !== 'blocked', raw: l.map(function (x) { return '@' + x.join('|'); }).join('\n'),
      lines: l.map(function (x) { return { level: x[0], check: x[1], detail: x[2] }; })
    };
  }

  window.runtime = {
    EventsOn: function (name, f) { (handlers[name] = handlers[name] || []).push(f); }
  };

  window.go = { main: { App: {
    Version: function () { return Promise.resolve('0.1.0'); },
    DefaultPassword: function () { return Promise.resolve('default-password'); },
    Cancel: function () { cancelled = true; return Promise.resolve(); },
    Discover: function () {
      return wait(900).then(function () {
        if (mode === 'nocable') return { hasLinkLocal: false, hosts: null };
        if (query.get('missing')) return { hasLinkLocal: true, hosts: [] };
        if (mode === 'sshclosed') return { hasLinkLocal: true, hosts: [{ host: '169.254.1.0', sshOpen: false }] };
        return { hasLinkLocal: true, hosts: [{ host: '169.254.1.0', sshOpen: true }, { host: '169.254.199.99', sshOpen: false }] };
      });
    },
    Connect: function (req) {
      return wait(700).then(function () {
        if (mode === 'nocable') return fail('no_cable');
        if (mode === 'sshclosed') return fail('ssh_closed: dial tcp ' + req.host + ':' + req.port + ': connect: connection refused');
        if (mode === 'badpass') return fail('auth_failed');
        if (mode === 'hostkey' && !req.acceptNewHostKey) return fail('host_key_changed: ' + info().fingerprint);
        connected = true;
        return info();
      });
    },
    Disconnect: function () { connected = false; return Promise.resolve(); },
    UnitInfo: function () { return connected ? Promise.resolve(info()) : fail('not_connected'); },
    Releases: function () {
      return wait(400).then(function () { return { offline: mode === 'offline', releases: list.map(function (r) { return Object.assign({}, r); }) }; });
    },
    Download: function (tag) {
      if (mode === 'offline') return fail('offline: dial tcp: lookup github.com: no such host');
      return run(fetchSteps(tag)).then(function () { got(tag); });
    },
    CheckCompat: function (tag) {
      return run(fetchSteps(tag).concat([['upload', 1, 'upload 3.4 MB to /tmp'], ['compat', 1, 'carplayd --compat']])).then(function () { got(tag); return report(); });
    },
    Install: function (tag) {
      var first = fetchSteps(tag).concat([['upload', 1, 'upload 3.4 MB to /tmp'], ['compat', 1, 'carplayd --compat']]);
      return run(first).then(function () {
        got(tag);
        if (mode === 'blocked') {
          emit('progress', { step: 'compat', state: 'failed', percent: -1 });
          return fail('compat_blocked: ' + report().raw.split('\n').filter(function (l) { return /^@block/.test(l); }).join('\n'));
        }
        return run([['dryrun', 0.800, 'install.sh --dry-run'], ['backup', 0.800, 'carplay.conf saved'], ['install', 3, 'uninstall.sh --keep-data\ninstall.sh --mode safe']]);
      }).then(function () {
        if (mode === 'updatefail') {
          emit('progress', { step: 'install', state: 'failed', percent: -1 });
          return fail('install_failed: The previous version is installed again.\ninstall.sh: copy failed, exit code 1');
        }
        if (mode === 'connlost' && !lostOnce) {
          lostOnce = true;
          connected = false;
          installed = tag.slice(1);
          jobUntil = Date.now() + 9000 * speed;
          return fail('connection_lost: read tcp: connection reset by peer');
        }
        return run([['restore', 0.800, 'settings restored'], ['verify', 0.800, 'carplayd version ok']]).then(function () {
          installed = tag.slice(1);
          return { version: installed, backupPath: '/Users/me/Library/Application Support/EntryNav2CarPlayInstaller/backups/20261224-101500.tar', needsRestart: true };
        });
      });
    },
    Uninstall: function () {
      return run([['backup', 0.800, 'carplay.conf saved'], ['install', 2, 'uninstall.sh'], ['verify', 0.500, 'done']]).then(function () {
        installed = '';
        return { version: '', backupPath: '', needsRestart: true };
      });
    },
    Restart: function () { return wait(400).then(function () { connected = false; }); },
    SaveLogs: function () { return run([['logs', 1.500, 'app.log 48 KB']]).then(function () { return '/Users/me/Desktop/entrynav2-logs-20261224-101500.zip'; }); },
    CheckAppUpdate: function () {
      return wait(500).then(function () {
        if (mode === 'offline') return fail('offline: no such host');
        var yes = mode === 'appupdate';
        return { available: yes, current: '0.1.0', version: yes ? '0.2.0' : '0.1.0', prerelease: false, notes: '- Finds the head unit faster.\n- Clearer texts.', url: REPO + '/releases' };
      });
    },
    InstallAppUpdate: function () { return run([['appupdate', 2, 'download and verify']]); },
    OpenURL: function (url) { console.log('OpenURL ' + url); return Promise.resolve(); }
  } } };
}
