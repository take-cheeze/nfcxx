# The errors of CRuby's uri library: URI::InvalidURIError, InvalidComponentError and BadURIError raised and rescued (by
# their class and by URI::Error), with CRuby's messages. CRuby's value (uri_errors.want): the pinned mruby has no URI
require "uri"
def t
  yield
rescue URI::InvalidURIError => e
  [:invalid, e.class, e.message]
rescue URI::Error => e
  [:error, e.class, e.message]
rescue ArgumentError, TypeError => e
  [:arg, e.class, e.message]
end
r = []
r << t { URI("a b") } << t { URI.parse(nil) } << t { URI(nil) } << t { URI("\u00e9t\u00e9") } << t { URI("http://a/?%zz") }
r << t { URI.parse(3) } << t { URI("http://a b") } << t { URI("http://a/#a b") } << t { URI("ht tp://x") }
r << t { URI("http://a/").merge("x").host } << t { URI("/a").merge("b") } << t { URI("/a") + "http://x/" }
u = URI("http://a/b")
r << t { u.host = "a b" } << t { u.host = "" } << t { u.port = "x" } << t { u.port = "8x" } << t { u.scheme = "1x" }
r << t { u.path = "x" } << t { u.user = "a b" } << t { u.password = "p" } << t { u.opaque = "x" }
r << t { u.query = "%zz" } << t { u.userinfo = "a:b c" } << t { URI("x:y").path = "/p" } << t { URI("x:y").host = "h" }
r << t { URI("x:y").port = 1 } << t { URI("x:y").query = "q" } << t { URI("x:y").user = "u" }
r << t { URI("file:///x").user = "u" } << t { URI("file:///x").userinfo = "u" } << t { URI("file:///x").password = "p" }
r << t { URI.decode_www_form_component("%x") } << t { URI.decode_uri_component("100%") } << t { URI.decode_www_form("\u00e9") }
r << t { URI.join("/a", "b") } << t { URI.join(3) } << t { u.scheme = 1 }
begin
  URI.parse("<bad>")
rescue => e
  r << e.is_a?(URI::Error) << e.is_a?(StandardError)
end
r
