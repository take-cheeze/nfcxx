// Needs naraku's tables: case mapping and normalization of every script, the v flag's sets and strings.
function show() { console.log(Array.prototype.map.call(arguments, String).join(' ')); }
// case, normalization, regular expressions with every character's case
show('Straße ŉ ΑΣ ΑΣΑ İ ǅ'.toUpperCase(), 'ΑΣ ΑΣΑ Σ İI ǅ'.toLowerCase(), '𐐨'.toUpperCase() === '𐐀', '\u1E9B\u0323'.normalize('NFKD').length, '\u0041\u030A'.normalize() === '\u00C5', '\uAC01'.normalize('NFD').length, 'e\u0301'.normalize('NFC').length);
try { 'a'.normalize('x'); } catch (e) { show(e.constructor.name); }
show(/\u212a/i.test('k'), /\u212a/iu.test('k'), /\w/iu.test('\u017f'), /[^\W]/iu.test('\u212a'), /σ/i.test('ς'), /[а-я]/i.test('Ж'), /ß/i.test('ẞ'), /ß/iu.test('ẞ'), /(ǆ)\1/i.test('ǆǅ'));
show(/^[\w--[a-c]]+$/v.test('xyz'), /^[\w--[a-c]]$/v.test('a'), /^[\p{L}&&[a-zé]]+$/v.test('é'), /^[\q{abc|d}x]$/v.exec('abc')[0], /^\p{RGI_Emoji}$/v.test('👨‍👩‍👧'), /^\p{Emoji_Keycap_Sequence}$/v.test('1️⃣'), /[^\p{L}]/iv.test('A'), new RegExp('.', 'v').flags, new RegExp('.', 'v').unicodeSets);
['[a--b&&c]', '[a-z--b]', '[(]', '[&&]', '[^\\q{ab}]', '\\P{RGI_Emoji}'].forEach(function (p) { try { new RegExp(p, 'v'); show('ok', p); } catch (e) { show(e.constructor.name, p); } });
show(/(?<a\u0062>x)/.exec('x').groups.ab, /(?<π>x)/.exec('x').groups.π);
