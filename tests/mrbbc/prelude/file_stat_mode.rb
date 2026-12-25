# File::Stat's questions about the mode
require "socket"
def show(path)
  s = File.lstat(path)
  p [s.ftype, s.file?, s.directory?, s.symlink?, s.socket?, s.pipe?, s.chardev?, s.blockdev?, s.sticky?, s.setuid?, s.setgid?,
     s.world_readable?, s.world_writable?]
end
show("/tmp"); show("/dev/null"); show("/proc/self/exe")
dir = "/tmp/stat_mode_#{Process.pid}"
Dir.mkdir(dir)
File.write("#{dir}/f", "x"); File.chmod(0o6646, "#{dir}/f"); show("#{dir}/f")
File.chmod(0o600, "#{dir}/f"); show("#{dir}/f")
server = UNIXServer.new("#{dir}/s"); File.chmod(0o755, "#{dir}/s"); show("#{dir}/s"); server.close
File.unlink("#{dir}/f", "#{dir}/s"); Dir.rmdir(dir)
class Dish; def writable?(x) = 5; end
p File.writable?("/tmp"), File.writable?("/nonexistent"), File.readable?("/tmp")
