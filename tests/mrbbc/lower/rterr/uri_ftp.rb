# A URI of the ftp scheme (URI::FTP, whose path and typecode differ from URI::Generic's) is not lowered: the closed
# world's NotImplementedError (mrbbc_uri_send)
require "uri"
URI("ftp://example.com/a/b")
