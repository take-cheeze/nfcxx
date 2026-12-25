# IO and Dir reopened by the program and read as constants with no static slots (as on MMTk) and no host: the program's own
# singleton methods answer, and the runtime's I/O is still refused when it runs.
class IO
  def self.pipe = [:own, :pipe]
end
class Dir
  def self.marker = :dir_marker
end
def run_echo
  IO.popen("echo hi", &:read)
rescue NotImplementedError
  :popen_unhosted
end
[IO.pipe, Dir.marker, run_echo]
