# a singleton method added to File or Dir that calls the class's own methods bare
class Dir
  def self.made(path) = (mkdir(path, 0o700); children(path))
  def self.each_made(path) = [1].each { p entries(path).size }
  def self.gone(path) = rmdir(path)
end
class File
  def self.both(a, b) = join(a, b)
  def self.top(path) = [dirname(path), basename(path), extname(path), size(path)]
end
class Drawer < Dir
  def self.up(path) = Dir.made(path)
end
class Shelf; def join(a) = 1; def children(a) = 2; end
class Sheet
  def size = 5
  def go = size
end
path = "/tmp/host_self_#{Process.pid}"
p Dir.made(path)
Dir.each_made(path)
File.write(File.both(path, "a.txt"), "abc")
p File.top(File.both(path, "a.txt")).drop(1)
File.unlink(File.both(path, "a.txt"))
p Dir.gone(path)
p Drawer.up(path), Dir.gone(path), Sheet.new.go
