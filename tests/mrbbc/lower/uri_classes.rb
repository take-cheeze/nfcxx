# The classes of CRuby's uri library: URI::Generic, HTTP, HTTPS, WS, WSS and File by scheme, is_a? and === of them and of
# the module URI, DEFAULT_PORT and default_port. CRuby's value (uri_classes.want): the pinned mruby has no URI
require "uri"
r = []
h = URI("http://a/b")
s = URI.parse("https://a/b")
g = URI("/rel")
r << h.is_a?(URI::HTTP) << h.is_a?(URI::HTTPS) << s.is_a?(URI::HTTP) << s.is_a?(URI::Generic) << g.is_a?(URI::HTTP)
r << h.is_a?(URI) << g.kind_of?(URI::Generic) << (URI::HTTPS === s) << (URI::HTTPS === h) << (URI::Generic === "x")
r << h.instance_of?(URI::HTTP) << s.class << g.class << URI::HTTP.default_port << URI::HTTPS::DEFAULT_PORT
r << URI::Generic::DEFAULT_PORT << URI::WSS.default_port << h.default_port << g.default_port
r << (h.is_a?(URI::MailTo) || h.is_a?(URI::FTP) || h.is_a?(URI::LDAP))
case s
when URI::HTTPS then r << :https
when URI::HTTP then r << :http
end
r << URI::Error.ancestors.include?(StandardError) << URI::InvalidURIError.superclass << URI::BadURIError.superclass
r << URI::InvalidComponentError.superclass << URI.name << URI::HTTPS.name << URI::HTTPS.superclass
r
