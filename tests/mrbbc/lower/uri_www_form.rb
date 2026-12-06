# URI.encode_www_form, encode_www_form_component, encode_uri_component, decode_www_form(_component),
# decode_uri_component, URI.regexp and URI::DEFAULT_PARSER's escape, unescape and make_regexp. CRuby's value
# (uri_www_form.want): the pinned mruby has no URI. A non-ASCII result is shown by its bytes (mrbbc's String#inspect
# escapes them)
require "uri"
r = []
r << URI.encode_www_form([["a", 1], ["b c", nil], ["d", ["e", "f&"]], ["g", []], [:h, :i]])
r << URI.encode_www_form(a: "x y", "b" => "\u00e9", c: nil, d: 1.5) << URI.encode_www_form([]) << URI.encode_www_form({})
r << URI.encode_www_form_component("a b*-._~\u00e9/?=&") << URI.encode_uri_component("a b~+") << URI.encode_www_form_component(12)
r << URI.encode_www_form_component(nil) << URI.encode_www_form_component(:sym)
r << URI.decode_www_form_component("a+b%41%e3%81%82").bytes << URI.decode_uri_component("a+b%2F") << URI.decode_www_form_component("")
r << URI.decode_www_form("a=1&b=x+y&c&=d&e=%3D%26&&f=g=h&") << URI.decode_www_form("") << (URI.decode_www_form("k=%FF") == [["k", "\uFFFD"]])
r << URI.decode_www_form_component("%E3%81").valid_encoding?
r << ("see http://a.b/c?d now" =~ URI.regexp) << URI.regexp.match("x https://h:1/p?q#f y")[0]
r << ("ftp://x" =~ URI.regexp(%w[http https])) << ("go HTTPS://x" =~ URI.regexp(["http", "https"]))
r << URI::DEFAULT_PARSER.make_regexp(["mailto"]).match("a mailto:x@y b")[0]
r << URI::DEFAULT_PARSER.escape("a b<>\u00e9[]") << URI::DEFAULT_PARSER.escape("a(b) c", /[()]/)
r << URI::DEFAULT_PARSER.escape("a(b)", "()") << URI::DEFAULT_PARSER.unescape("%41%e3%81%82x%zz").bytes
r << URI::DEFAULT_PARSER.parse("http://p/q").to_s << URI::DEFAULT_PARSER.join("http://a/b", "c").to_s
r
