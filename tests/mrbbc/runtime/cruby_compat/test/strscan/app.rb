# The program side of the strscan test (strscan 3.1.8's C extension, unmodified, built against the layer): the calls Rails
# and its dependencies make of StringScanner. run.sh runs it under CRuby with the extension built by mkmf, and lowered by
# mrbbc with the extension built against the layer; the outputs must be the same. CRuby loads the extension with -rstrscan.

def show(label)
  value = yield
  puts "#{label}: #{value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

s = StringScanner.new('Fri Dec 12 1975 14:39')
show('scan word') { s.scan(/\w+/) }
show('scan space') { s.scan(/\s+/) }
show('scan miss') { s.scan(/\d+/) }
show('check') { s.check(/\w+/) }
show('pos') { s.pos }
show('matched') { [s.matched, s.matched?, s.matched_size] }
show('scan_until') { s.scan_until(/1975/) }
show('pre_match') { s.pre_match }
show('post_match') { s.post_match }
show('exist?') { s.exist?(/39/) }
show('skip_until') { s.skip_until(/:/) }
show('getch') { s.getch }
show('peek') { s.peek(5) }
show('rest') { s.rest }
show('rest_size') { s.rest_size }
show('eos?') { s.eos? }
show('bol?') { s.beginning_of_line? }
show('unscan') { s.unscan.pos }
show('charpos') { s.charpos }

m = StringScanner.new('key: value, other: thing')
show('groups') { m.scan(/(\w+): (\w+)/) ? [m[0], m[1], m[2], m[3], m.size, m.captures, m.values_at(0, 2)] : nil }
show('named') { m.scan(/, (?<k>\w+): (?<v>\w+)/) ? [m[:k], m["v"], m.named_captures] : nil }
show('bad name') { m[:nope] }
show('match?') { m.match?(/\s*\w+/) }
show('skip') { m.skip(/\s*/) }
show('search_full') { m.search_full(/\w+/, false, true) }
show('scan_full') { m.scan_full(/\w+/, true, false) }
show('empty') { StringScanner.new('').scan(/x*/) }
show('empty eos') { StringScanner.new('').eos? }

# this runtime inspects a non-ASCII String with \x escapes (mruby's byte-string build), so these print what is ASCII
t = StringScanner.new('こんにちは world')
show('utf8 scan') { v = t.scan(/\p{Hiragana}+/); [v.encoding, v == 'こんにちは', v.bytesize] }
show('utf8 charpos') { t.charpos }
show('utf8 pos') { t.pos }
show('utf8 getch') { c = t.getch; [c.encoding, c.ord] }
show('utf8 rest') { [t.rest.bytesize, t.rest.encoding] }

str = +'abc def'
w = StringScanner.new(str)
show('string') { [w.string.equal?(str), w.string] }
w.string = 'xyz'
show('reset string') { [w.pos, w.scan(/x/), w.string] }
w.terminate
show('terminate') { [w.eos?, w.pos] }
w.reset
show('reset') { w.pos }
show('pos=') { w.pos = 2; w.rest }
show('pos= bad') { w.pos = 99 }
show('string_pos_small') { w.pos = 1; w.scan_until(/z/) }
show('inspect') { StringScanner.new('hello world').inspect }
show('inspect after') { x = StringScanner.new('hello world'); x.scan(/hello/); x.inspect }
show('fixed anchor') { y = StringScanner.new('ab'); y.pos = 1; [y.scan(/^b/), StringScanner.new('ab', fixed_anchor: true).tap { |z| z.pos = 1 }.scan(/^b/)] }

c = StringScanner.new('a,b,c')
tokens = []
tokens << c.scan(/\w/) until c.eos? || (c.skip(/,/); c.eos?)
show('tokens') { tokens }


show('setup error') { StringScanner.new(nil) }
show('scan bad arg') { StringScanner.new('a').scan(1) }

# dup and clone make a scanner of their own: the copy's position moves apart from the original's
d = StringScanner.new('abc def')
d.scan(/abc/)
e = d.dup
show('dup pos') { [d.pos, e.pos] }
show('dup scan') { [d.scan(/ /), e.scan(/ d/), d.pos, e.pos] }
show('clone pos') { c = d.clone; c.scan(/ /); [d.pos, c.pos, c.string.equal?(d.string)] }
