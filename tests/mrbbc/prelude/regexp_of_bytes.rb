# frozen_string_literal: false

# regexps of bytes, joined and interpolated (net-imap's UTF-8 patterns)
T1 = /[\x80-\xBF]/n
T3 = Regexp.union(/\xE0[\xA0-\xBF]#{T1}/n, /\xED[\x80-\x9F]#{T1}/n, /[\xE1-\xEC]#{T1.source * 2}/n)
p "\xE0\xA0\x80".b.match?(T3), "\xE0\x80\x80".b.match?(T3), "abc".b.match?(T3)
A = /[\x01-\x7F]/n
TC = Regexp.union(A, T3)
TX = /#{Regexp.union TC, T1}+/n
p "ab\xE0\xA0\x80".b[TX].bytesize
def escaped(x) = Regexp.escape(x)
p escaped(:en), escaped(:"a.b"), escaped("a+b"), Regexp.quote(:"x*")
