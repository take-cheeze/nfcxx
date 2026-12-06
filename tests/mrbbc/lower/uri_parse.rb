# URI(str) and URI.parse of CRuby's uri library (mrbbc_kernel_uri, mrbbc_uri_send): the RFC 3986 parser, the classes by
# scheme and the readers. CRuby's value (uri_parse.want): the pinned mruby has no URI
require "uri"
r = []
u = URI("http://user:pw@Example.COM:8080/a/b?q=1&r=%20#frag")
r << u.class << u.scheme << u.decoded_user << u.password << u.userinfo << u.host << u.hostname << u.port << u.path
r << u.query << u.fragment << u.opaque << u.to_s << u.inspect
v = URI.parse("HTTPS://[::1]/x")
r << [v.class, v.scheme, v.host, v.hostname, v.port, v.path, v.query, v.userinfo, v.default_port, v.to_s]
w = URI("http:foo?bar")
r << [w.opaque, w.path, w.query, w.host, w.port, w.request_uri, w.to_s, w.hierarchical?]
rel = URI("//a.example/b?c d")
r << [rel.class, rel.scheme, rel.host, rel.port, rel.path, rel.query, rel.absolute?, rel.relative?, rel.to_s]
r << [URI("/x/y").path, URI("x/y").path, URI("").path, URI("?q").query, URI("#f").fragment, URI("x").to_s]
r << URI("http://a").request_uri << URI("http://a/b?c").request_uri << URI("http://a").path << URI("http://a").to_s
r << [URI("ws://a/b").class, URI("ws://a/b").port, URI("wss://a").port, URI("wss://h/p?q").request_uri]
f = URI("file:///etc/hosts")
r << [f.class, f.host, f.port, f.path, f.to_s, URI("file://localhost/x").host]
r << [URI("http://a:80/").to_s, URI("http://a:/").port, URI("http://a:/").to_s, URI("https://a:443").to_s]
r << [URI("http://a:8/").authority, URI("http://a/").authority, URI("http://a:8/").origin, URI("x:y").authority]
r << [URI("foo://u@h:1/p").class, URI("foo://u@h:1/p").authority, URI("foo://h").port]
r << [URI("http://a/?a b|c#d").query, URI("http://a/?x%z1%41").query, URI("http://a").absolute]
r << [URI("http://192.168.0.1:3000/").host, URI("http://[v1.fe]/").hostname, URI("mysql2://u:p@db/x").scheme]
r << URI(u).equal?(u)
r
