# An uncaught URI::BadURIError of merging two relative URIs (+), with CRuby's message (uri_relative_merge.want: the pinned
# mruby has no URI)
require "uri"
URI("a/b") + "c"
