# A URI's user reader is not lowered (uri_method): in Discourse the name is a User's far more often than a URI's, so
# the call stays a refusal
require "uri"
URI("http://me@example.com/").user
