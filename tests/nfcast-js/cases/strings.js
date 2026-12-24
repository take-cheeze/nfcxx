// Strings: methods, templates, UTF-16.
const log = (...xs) => console.log(xs.map(x => typeof x === 'string' ? JSON.stringify(x) : String(x)).join(' '));
const s = 'Hello, World';
log(s.length, s[0], s[99], s.charAt(4), s.charAt(99), s.charCodeAt(1), s.charCodeAt(99), s.at(-1), s.codePointAt(0));
log(s.indexOf('o'), s.indexOf('o', 5), s.lastIndexOf('o'), s.indexOf('z'), s.includes('World'), s.startsWith('Hell'), s.startsWith('World', 7), s.endsWith('ld'), s.endsWith('Hello', 5));
log(s.slice(7), s.slice(-5, -2), s.slice(3, 1), s.substring(3, 1), s.substring(-2, 2), s.substr(7, 3), s.substr(-5), s.toUpperCase(), s.toLowerCase());
log('  pad  '.trim(), '  pad  '.trimStart(), '  pad  '.trimEnd(), '\t\n x \u3000'.trim(), 'ab'.repeat(3), ''.repeat(5), 'x'.padStart(4), 'x'.padEnd(4, 'ab'), '12'.padStart(5, '0'));
log('a,b,,c'.split(','), 'a,b,,c'.split(',', 2), 'abc'.split(''), 'abc'.split(), ''.split(','), ''.split(''), 'a--b'.split('--'));
log('a-b-c'.replace('-', '+'), 'a-b-c'.replaceAll('-', '+'), 'abc'.replace('b', '[$&$$]'), 'abc'.replace('b', (m, i, all) => m.toUpperCase() + i + all.length), 'aaa'.replaceAll('a', 'b'));
log('a'.concat('b', 1, null), 'b'.localeCompare('a'), 'a'.localeCompare('a'), 'abc' < 'abd', 'Z' < 'a', 'a' + 1 + 2, 1 + 2 + 'a');
log(String.fromCharCode(72, 105), String.fromCodePoint(0x1f600).length, '\u00e9'.length, '\x41\u{1f600}'.length, 'tab\there', 'q"uo\'te', "it's", 'line\
continued');
const jp = '日本語テキスト';
log(jp.length, jp[1], jp.slice(2, 4), jp.indexOf('テ'), jp.charCodeAt(0), [...jp].length, jp.split('').reverse().join(''));
const emoji = 'a😀b';
log(emoji.length, [...emoji].length, emoji.codePointAt(1), emoji.charCodeAt(1), Array.from(emoji).join('|'));
const name = 'world', n = 3;
log(`hello ${name}!`, `${n} + ${n} = ${n + n}`, `nested ${`inner ${n * 2}`} done`, `multi
line`, `brace ${ { a: 1 }.a } and \${escaped} \` tick`, ``);
log(`${[1, 2]}`, `${{}}`, `${null} ${undefined} ${true}`, `a${''}b`, `${() => 1}`.length > 0);
let acc = '';
for (const ch of 'héllo') acc += ch.toUpperCase() + '.';
log(acc, 'ÀÉ'.toLowerCase(), 'straße'.toUpperCase().length);
log(typeof String(1), typeof new String('x'), new String('abc').length, new String('abc') + 'd', Object.keys('ab').join(), 'abc'.toString(), 'x'.valueOf());
log('abc'.at(0), 'abc'['length'], 'abc'.hasOwnProperty('length'), 'abc'.hasOwnProperty(1), '1' in ['a', 'b'], 'key' in { key: 1 });
log(' 12 ' * 2, '3' + 4 + 5, 3 + 4 + '5', '10' / '4', 'a' * 1, 'b' > 'a', '2' > '12', 2 > '12');
log(encodeURIComponentish('a b'));
function encodeURIComponentish(x) { return x.split(' ').join('%20'); }
(function () {
  function t(f) { try { return String(f().length); } catch (e) { return e.constructor.name; } }
  var m = 'x'.repeat(1 << 20);
  console.log(t(() => m.replace('x', '$`$&$\''.repeat(1 << 12))), t(() => m.concat(...Array(1 << 10).fill(m))), t(() => m.replaceAll('x', m)), 'aXbXc'.replaceAll('X', "[$`$&$']"));
})();
