// Every pattern with every set of flags over every subject, through each method: the results of one pattern as a hash.
var out = []; function s(x) { out.push(JSON.stringify(x)); }
var subjects = ['', 'a', 'aaa', 'aaab', 'baaac', 'ab\ncd\r\nef', '123abc456', 'foo.bar,baz;', '\u{1F600}\u{1F601}a', 'xAyAz', '<a><b>c</b></a>', 'éÉß', '   lead', 'k="v" w="x y"'];
var pats = ['a*', 'a+', 'a*?', 'a+?b', 'a{2}', 'a{1,2}', 'a{1,2}?', 'a{0}b?', '\\d+', '\\d*', '\\w+\\s?', '[^,;]+', '.*', '.+?', '.*b', '.*?c', '(a+)b', '(a*)*', '(a|b)+c', '(?:a+)+b', '\\s+', '^\\s*', '\\s*$', '\\w+$', '^.*$', '[a-c]+[c-e]', '[a-c]+c', '"[^"]*"', '(\\w)="([^"]*)"', '<(\\w+)>.*</\\1>', '(?=a+)a', '(?!a+)\\w', '(?<=a+)b', '(?<=\\d+)[a-z]+', 'a+a+b', 'x.*z', '\\b\\w+\\b', '[^]*', 'é+', '(?:)', '(\\d+)?abc', '[^a]*a', '.*,.*', '\\w+?\\d', 'a?a?a?aaa'];
var flags = ['', 'g', 'i', 'm', 's', 'u', 'y', 'gi', 'gm', 'gs', 'gu', 'gy', 'giu', 'gms'];
pats.forEach(function (p) { out = []; flags.forEach(function (f) { subjects.forEach(function (t) {
  var r = new RegExp(p, f), line = [];
  line.push(t.match(r), r.lastIndex); line.push(t.replace(r, '[$&|$1|$`|$\'|$$|$2]'), r.lastIndex); line.push(t.replace(r, function () { return '<' + Array.prototype.slice.call(arguments, 0, -1).join('!') + '>'; }), r.lastIndex);
  line.push(t.split(r), t.split(r, 2), t.search(r), r.lastIndex, r.test(t), r.lastIndex, r.test(t), r.lastIndex); r.lastIndex = 1; line.push(r.exec(t), r.lastIndex);
  s(line);
}); });
  var h = 0, all = out.join('\n'); for (var i = 0; i < all.length; i++) h = (h * 31 + all.charCodeAt(i)) | 0;
  console.log(p, all.length, h);
});
