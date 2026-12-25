# Without a host that has processes, fork is refused when it runs, and a program can ask first. (tests/nfcast-rb/run.sh runs
# this with a host too: the children end at once and are waited for, so that the value is the same every time.)
def self_fork
  Process.wait(fork { exit!(0) })
  :forked
rescue NotImplementedError
  :fork_unhosted
end
def process_fork
  pid = Process.fork
  exit!(0) if pid.nil?
  Process.wait(pid)
  :process_forked
rescue NotImplementedError
  :process_fork_unhosted
end
[Process.respond_to?(:fork), self_fork, process_fork]
