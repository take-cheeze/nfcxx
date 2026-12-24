# A program that defines fork, syscall, IO.pipe and JSON itself: its own definitions win over the lowering of the host ones.
def fork = :top_fork
def syscall(*a) = a
p fork, syscall(1, 2)
class IO
  def self.pipe = :patched_pipe
end
p IO.pipe
module JSON
  def self.parse(x) = "own #{x}"
end
require "json" if false
p JSON.parse("q")
