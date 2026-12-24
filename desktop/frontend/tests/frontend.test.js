// Run with: node --test desktop/frontend/tests/
import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { I18N } from '../dist/i18n.js';
import * as app from '../dist/lib.js';

const here = import.meta.dirname;
const dist = path.join(here, '..', 'dist');
const scripts = fs.readdirSync(dist).filter((f) => f.endsWith('.js'));
const read = (f) => fs.readFileSync(path.join(dist, f), 'utf8');
const apiGo = fs.readFileSync(path.join(here, '..', '..', 'internal', 'api', 'api.go'), 'utf8');
const goCodes = [...apiGo.matchAll(/^\s*Err\w+\s*=\s*"([a-z0-9_]+)"/gm)].map((m) => m[1]);

test('both languages have the same keys and placeholders', () => {
  assert.deepEqual(Object.keys(I18N.tr).sort(), Object.keys(I18N.en).sort());
  const holes = (s) => (s.match(/\{\w+\}/g) || []).sort();
  for (const k of Object.keys(I18N.en)) {
    assert.ok(I18N.en[k].trim() && I18N.tr[k].trim(), k + ' is empty');
    assert.deepEqual(holes(I18N.tr[k]), holes(I18N.en[k]), k);
  }
});

test('every error code of api.go is known and has a text', () => {
  assert.ok(goCodes.length >= 20);
  assert.deepEqual([...app.ERROR_CODES].sort(), [...goCodes].sort());
  for (const code of [...goCodes, 'unknown']) {
    for (const lang of ['en', 'tr']) {
      assert.ok(I18N[lang][`err.${code}.title`], `${lang} ${code} title`);
      assert.ok(I18N[lang][`err.${code}.text`], `${lang} ${code} text`);
    }
  }
});

test('every progress step of api.go has a name', () => {
  const steps = /Steps: ([\s\S]*?)\.\n/.exec(apiGo)[1].replace(/\/\//g, '').split(',').map((s) => s.trim());
  assert.ok(steps.includes('install'));
  for (const s of steps) assert.ok(I18N.en['step.' + s], s);
});

test('every text key in the code exists, and every text is used', () => {
  const code = scripts.filter((f) => !/i18n|mock/.test(f)).map(read).join('\n');
  const groups = new Set(Object.keys(I18N.en).map((k) => k.split('.')[0]));
  const used = [...code.matchAll(/'([a-z]+\.\w[\w.]*)'/g)].map((m) => m[1]).filter((k) => groups.has(k.split('.')[0]) && !k.endsWith('.'));
  assert.ok(used.length > 100);
  for (const k of used) assert.ok(k in I18N.en, k + ' is missing');
  // These are put together from a part and a name.
  const built = /^(err|step|state|channel|nav|act|op|cable|missing|ssh|lost|wire)\./;
  for (const k of Object.keys(I18N.en)) assert.ok(built.test(k) || used.includes(k), k + ' is not used');
});

test('parseError', () => {
  assert.deepEqual(app.parseError('auth_failed'), { code: 'auth_failed', detail: '' });
  assert.deepEqual(app.parseError(new Error('install_failed: a: b\nc')), { code: 'install_failed', detail: 'a: b\nc' });
  assert.deepEqual(app.parseError('strange_code: x'), { code: 'unknown', detail: 'strange_code: x' });
  assert.deepEqual(app.parseError(new Error('Something broke')), { code: 'unknown', detail: 'Something broke' });
  assert.deepEqual(app.parseError(undefined), { code: 'unknown', detail: '' });
});

test('only links of the project are accepted', () => {
  const repo = 'https://github.com/oguzkarcan/EntryNav2-CarPlay';
  for (const ok of [repo, repo + '/issues/1', repo + '#first-install', repo + '?tab=x']) assert.equal(app.repoUrl(ok), ok);
  for (const bad of [repo + '-evil', repo + '/../../other/x', repo + '/%2e%2e/x', 'http://github.com/oguzkarcan/EntryNav2-CarPlay',
    'https://github.com@evil.example/oguzkarcan/EntryNav2-CarPlay', 'javascript:alert(1)', '#x', '', null]) assert.equal(app.repoUrl(bad), '', String(bad));
});

test('Markdown blocks', () => {
  const md = app.parseMarkdown('# Title\n\n- one\n  more\n- **two**\n\n1. first\n\ntext\nsame line\n\n---\n\n| a | b |\n|---|---|\n| 1 | 2 |\n\n```sh\n# no heading\n```\n');
  assert.deepEqual(md.map((b) => b.t), ['h', 'ul', 'ol', 'p', 'pre', 'pre']);
  assert.deepEqual(md[1].items[0], [{ t: 'text', text: 'one more' }]);
  assert.equal(md[1].items[1][0].t, 'bold');
  assert.deepEqual(md[3].kids, [{ t: 'text', text: 'text same line' }]);
  assert.equal(md[4].text, '| a | b |\n| 1 | 2 |');
  assert.equal(md[5].text, '# no heading');
  assert.deepEqual(app.parseMarkdown(null), []);
});

test('Markdown keeps HTML as text and drops foreign links', () => {
  const kids = (s) => app.parseMarkdown(s)[0].kids;
  assert.deepEqual(kids('<img src=x onerror=alert(1)>'), [{ t: 'text', text: '<img src=x onerror=alert(1)>' }]);
  assert.deepEqual(kids('[a](https://evil.example/)'), [{ t: 'text', text: 'a' }]);
  assert.deepEqual(kids('[a](javascript:alert)'), [{ t: 'text', text: 'a' }]);
  assert.equal(kids('[a](https://github.com/oguzkarcan/EntryNav2-CarPlay/issues)')[0].t, 'link');
  assert.deepEqual(kids('`**x**`'), [{ t: 'code', text: '**x**' }]);
});

test('Markdown parser is fast on hostile input', () => {
  const start = Date.now();
  for (const s of ['**', '[', '`', '![', '[a](', '- ', '* * ', '#', '|']) app.parseMarkdown(s.repeat(60000));
  assert.ok(Date.now() - start < 5000);
});

test('version order and the word on the install button', () => {
  assert.equal(app.compareVersions('v0.4.3-beta.1', '0.4.3'), -1);
  assert.equal(app.compareVersions('v0.4.2-beta.10', 'v0.4.2-beta.9'), 1);
  assert.equal(app.compareVersions('v0.4.2', '0.4.2'), 0);
  assert.equal(app.compareVersions('speaker-test-1', '0.4.2'), null);
  assert.equal(app.installAction('v0.4.2', ''), 'install');
  assert.equal(app.installAction('v0.4.2', '?'), 'install');
  assert.equal(app.installAction('v0.4.2', '0.4.2'), 'reinstall');
  assert.equal(app.installAction('v0.4.2', '0.4.1'), 'update');
  assert.equal(app.installAction('v0.4.2', '0.4.3-beta.1'), 'back');
});

test('no unsafe HTML, no external resources, strict CSP', () => {
  for (const f of scripts) {
    assert.doesNotMatch(read(f), /innerHTML|outerHTML|insertAdjacentHTML|document\.write|\beval\(|new Function/, f);
  }
  const html = read('index.html');
  assert.match(html, /default-src 'none'; script-src 'self'/);
  assert.doesNotMatch(html, /unsafe-|https?:|mock\.js|\son\w+=|style=/);
  assert.doesNotMatch(read('style.css'), /url\(|@import/);
});

test('the sentences about a failed job match the backend', () => {
  const job = fs.readFileSync(path.join(here, '..', '..', 'internal', 'unit', 'job.go'), 'utf8');
  const pairs = [...read('ui.js').matchAll(/\['([^']+)', '(job\.\w+)'\]/g)];
  assert.equal(pairs.length, 5);
  for (const [, text, key] of pairs) {
    assert.ok(job.includes(text), text);
    assert.ok(key in I18N.en, key);
  }
  assert.ok(job.includes('The job did not start') && read('state.js').includes('The job did not start'));
  // A way back that left / writable asks for a restart instead of forbidding one.
  const mark = /STILL_WRITABLE = '([^']+)'/.exec(read('ui.js'))[1];
  assert.ok(job.includes(mark), mark);
  assert.ok('job.writable' in I18N.en && 'job.writable' in I18N.tr);
});
