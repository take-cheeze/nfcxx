# An uncaught URI::InvalidURIError of URI.parse (mrbbc_uri_send), with CRuby's message (uri_invalid.want: the pinned mruby has
# no URI)
require "uri"
URI.parse("http://exa mple.com/")
