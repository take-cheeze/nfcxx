# Without a host that has processes, fork is refused when it runs, and a program can ask first.
def self_fork
  fork { 1 }
rescue NotImplementedError
  :fork_unhosted
end
def process_fork
  Process.fork
rescue NotImplementedError
  :process_fork_unhosted
end
[Process.respond_to?(:fork), self_fork, process_fork]
