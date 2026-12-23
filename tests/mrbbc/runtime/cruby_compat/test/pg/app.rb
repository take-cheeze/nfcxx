# pg's C extension (unmodified; not its Ruby part) against libpq, under CRuby and lowered: what needs no server
# pg's Init evaluates `IPAddr.new.instance_variables`; CRuby has ipaddr loaded, the lowered program gets this stand-in
unless defined?(IPAddr)
  class IPAddr
    def initialize
      @addr = @family = @mask_addr = 0
    end
  end
end
require 'pg_ext'

def show(label)
  value = yield
  puts "#{label}: #{value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}"
end

show('library') { PG.library_version > 160000 }
show('threadsafe') { PG.threadsafe? }
show('escape') { PG::Connection.escape_string("it's a \\ test") }
show('quote ident') { PG::Connection.quote_ident('weird "name"') }
show('escape bytea') { PG::Connection.escape_bytea("a\x00b") }
show('unescape bytea') { PG::Connection.unescape_bytea('\\x616263') }
