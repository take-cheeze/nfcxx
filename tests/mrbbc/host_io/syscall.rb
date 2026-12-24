# Kernel#syscall, by the numbers of the machine it runs on.
arm = File.exist?("/lib/ld-linux-aarch64.so.1")
write = arm ? 64 : 1
getpid = arm ? 172 : 39
close = arm ? 57 : 3
$stdout.sync = true
p syscall(getpid) == Process.pid
p syscall(write, 1, +"by syscall\n", 11)
begin
  syscall(close, 999)
rescue Errno::EBADF => e
  p e.class
end
begin
  syscall(write, 1, "frozen\n".freeze, 7)
rescue FrozenError => e
  p e.class
end
