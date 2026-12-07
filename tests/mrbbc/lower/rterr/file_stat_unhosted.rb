# File.stat, File.mtime and File::Stat's methods lower (the host calls of the libuv runtime, mrbbc_stat_send); the runtime of
# these tests has no host, so File.stat is a NotImplementedError (tests/bc2cpp/mrbbc_uv.rb runs them hosted)
def info(path)
  st = File.stat(path)
  [st.size, st.file?, st.directory?, st.mtime == File.mtime(path)]
end
info("Lan_Master.nes")
