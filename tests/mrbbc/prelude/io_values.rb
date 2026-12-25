# frozen_string_literal: false

# Array#* of a String in a variable, File#external_encoding, File.readlink and ARGF as a value
def j(a, s) = a * s
p j([1, 2], "-"), j([1, 2], 2), j(2, 3)
p %w[A B] * "::"
p File.open(__FILE__).external_encoding
p defined?(ARGF)
def rl(n) = File.readlink(n)
begin; rl("/proc/self/nope"); rescue => e; p e.class; end
File.symlink("/etc/hostname", "/tmp/mrbbc-readlink-#{Process.pid}"); p rl("/tmp/mrbbc-readlink-#{Process.pid}"); File.delete("/tmp/mrbbc-readlink-#{Process.pid}")

class Ps
  class << self
    AID = ARGF.object_id
    def e?(x)
      x.object_id != AID and x.respond_to?(:eof) and x.eof?
    end
  end
end
p Ps.e?(ARGF), Ps.e?(3)
