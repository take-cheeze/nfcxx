# fork beside a class that has a fork of its own
class Road; def fork = :road; def go = fork; end
class Runner
  def bare = Process.wait2(fork { exit!(3) })[1].exitstatus
  def named = Process.wait2(Process.fork { exec("exit 4") })[1].exitstatus
end
$stdout.flush
p Road.new.go, Road.new.fork, Runner.new.bare, Runner.new.named
if (pid = fork)
  p Process.wait2(pid)[1].exitstatus
else
  exit!(6)
end
p Thread.fork { 7 }.value
module Process
  def self.fork = :own
end
p Process.fork
