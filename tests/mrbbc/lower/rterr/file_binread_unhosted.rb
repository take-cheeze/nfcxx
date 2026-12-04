# File.binread, File.binwrite, File.readable? and IO.read lower (the host calls of the libuv runtime); the runtime of these
# tests has no host, so the first one run is a NotImplementedError (tests/bc2cpp/mrbbc_uv.rb runs them hosted)
def rom(path)
  return nil unless File.readable?(path)
  File.binread(path)
end
def save(path, wrk)
  File.binwrite(path, wrk.pack("C*"))
end
def plain(path)
  IO.read(path)
end
rom("Lan_Master.nes")
