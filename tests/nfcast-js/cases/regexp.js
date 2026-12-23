// regexp: see the file's own lines; the expected output is Node.js's (regen.sh).
const j = x => JSON.stringify(x);
console.log(/a(b+)c/.exec('xabbbc').join(), /^\d{2,3}-(\w+)$/.test('12-ab'), 'a1b22c333'.match(/\d+/g).join(), 'A-b_c'.replace(/[-_](\w)/g, (m, c) => c.toUpperCase()));
console.log('2026-12-23'.replace(/(\d+)-(\d+)-(\d+)/, '$3/$2/$1 [$&] $$ $`|$\''), 'aaa'.replace(/a/g, 'b'), 'a,b; c'.split(/[,;]\s*/).join('|'), 'abc'.split(/(b)/).join('|'), 'x'.search(/y/), 'hello'.search(/l+/));
console.log(j('<note:5> <Tag:abc>'.match(/<(\w+):(\w+)>/)), j('<a:1><b:2>'.match(/<(\w+):(\w+)>/g)), j([...'a1b2'.matchAll(/([a-z])(\d)/g)].map(m => m[1] + m[2] + m.index)));
console.log(j(/(?<year>\d{4})-(?<m>\d\d)/.exec('on 2026-12').groups), '2026-12'.replace(/(?<y>\d+)-(?<m>\d+)/, '$<m>/$<y>'), /(a)|(b)/.exec('b').map(String).join(), /(?:a|ab)(?:c|bcd)(?:d*)/.exec('abcd')[0]);
console.log(/a.c/s.test('a\nc'), /a.c/.test('a\nc'), /^b/m.test('a\nb'), /\bfoo\b/.test('a foo b'), /FOO/i.test('foo'), /[^a-c]+/.exec('abcdef')[0], /\u0041\x42\t?/.test('AB'), /[\d\s-]+/.exec('a1 2-3b')[0]);
console.log(/(?=a)a/.test('a'), /a(?!b)/.exec('abac').index, /(?<=\$)\d+/.exec('cost $42')[0], /(?<!\$)\b\d+/.exec('$1 22')[0], /(\w)\1/.exec('hello')[0], /a*?b/.exec('aaab')[0], /a{2,}?/.exec('aaaa')[0], /(a*)*b/.test('aaaa'));
var re = /o/g; console.log(re.test('foo'), re.lastIndex, re.test('foo'), re.lastIndex, re.test('foo'), re.lastIndex, /a/y.test('ba'), String(/a\/b/g), re.source, re.flags, re.global, /x/.sticky);
console.log(new RegExp('a+', 'gi').toString(), new RegExp(/x/g).flags);
