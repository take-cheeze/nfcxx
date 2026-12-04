# require and require_relative of a closed program: every source is compiled in, so a load is a no-op giving false
a = require "zlib"
b = require_relative "optcarrot/mapper/mmc1"
def load_more(name)
  require name
end
[a, b, load_more("stackprof")]
