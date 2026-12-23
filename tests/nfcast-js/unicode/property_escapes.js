// \p{...} in regular expressions (needs naraku's Unicode tables: tests/nfcast-js/run.sh runs it only with them).
function log() { console.log(Array.prototype.slice.call(arguments).map(String).join(' ')); }
log(/\p{Lu}/u.test('A'), /\p{Lu}/u.test('a'), /^\p{Script=Greek}+$/u.test('αβγ'), /\p{sc=Latn}/u.test('α'), /\P{L}/u.test('1'), /[\p{N}\p{Alphabetic}]+/u.exec('abc123!')[0]);
log(/\p{Emoji}/u.test('😀'), /^\p{scx=Hira}$/u.test('ー'), /\p{General_Category=Decimal_Number}/u.test('٣'), /[^\p{L}]/u.test('é'), '日本語 text'.match(/\p{Script=Han}+/u)[0], /\p{ASCII}/u.test('é'), /\p{Any}/u.test('\u{10FFFF}'));
for (var src of ['\\p{Foo}', '\\p{lu}', '\\p{Script=Nope}', '\\p{L', '\\p{Script}']) { try { new RegExp(src, 'u'); log('ok'); } catch (e) { log(e.name); } }
log(/\p{L}/.test('p{L}'), 'aBc'.replace(/\p{Ll}/gu, '_'), /\p{Lu}/iu.test('a'));
