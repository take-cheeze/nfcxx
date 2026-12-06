# The setters of a URI (scheme=, host=, hostname=, port=, path=, query=, fragment=, user=, password=, userinfo=, opaque=):
# CRuby's checks and escapes. CRuby's value (uri_setters.want): the pinned mruby has no URI
require "uri"
r = []
u = URI("http://user:pw@a/b")
u.host = "x.y"
r << u.to_s << u.userinfo
u.port = 81
u.scheme = "HTTPS"
u.query = "a=b c\n|d#"
u.path = "/q"
u.fragment = "f g\u00e9"
r << u << u.to_s << u.port << u.scheme << u.class << u.query << u.fragment
u.port = "8443"
r << u.port
u.port = nil
r << u.to_s
u.hostname = "::1"
r << u.host << u.hostname
u.hostname = "[::2]"
r << u.host
u.user = "me:secret"
r << [u.decoded_user, u.password, u.userinfo, u.to_s]
u.password = "other"
r << u.userinfo
u.userinfo = "x"
r << [u.decoded_user, u.password]
u.userinfo = ["y", "z"]
r << u.userinfo
u.query = nil
u.fragment = nil
u.path = ""
r << u.to_s
g = URI("x/y")
g.path = "z"
g.opaque = nil
r << g.to_s
o = URI("mailto2:a@b")
r << [o.opaque, o.path]
o.opaque = "c@d"
r << o.to_s
f = URI("file:///etc")
f.host = "localhost"
r << f.host
f.host = "h"
r << f.to_s
r
