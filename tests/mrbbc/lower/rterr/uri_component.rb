# An uncaught URI::InvalidComponentError of a setter (port=), with CRuby's message (uri_component.want: the pinned mruby
# has no URI)
require "uri"
u = URI("https://example.com/")
u.port = "80a"
