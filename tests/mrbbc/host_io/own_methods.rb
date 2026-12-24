# Programs whose own classes and method_missing have the names the host lowering binds (closed world: the receiver decides).
class Reader
  def gets = "own gets"
  def eof? = :own_eof
  def readbyte = 7
  def getbyte = 8
  def close_write = :own_close
  def readpartial(n) = "own #{n}"
end
class Ghost
  def method_missing(name, *args) = [name, args]
  def respond_to_missing?(*) = true
end
[Reader.new, Ghost.new].each { |r| p r.gets, r.eof?, r.readbyte, r.getbyte, r.close_write, r.readpartial(3) }
module Shop
  class IO
    def self.popen(x) = "shop popen #{x}"
    def self.pipe = :shop_pipe
    def self.for_fd(n) = [:shop_fd, n]
  end
  module Process
    def self.fork = :shop_fork
  end
  class File
    def self.readlink(x) = "shop link #{x}"
  end
  def self.run = [IO.popen("a"), IO.pipe, IO.for_fd(3), Process.fork, File.readlink("q")]
end
p Shop.run
class Task
  def fork = :own_fork
  def syscall(n) = n + 1
  def run = [fork, syscall(1)]
end
p Task.new.run
begin
  5.gets
rescue NoMethodError => e
  puts "no method"
end
