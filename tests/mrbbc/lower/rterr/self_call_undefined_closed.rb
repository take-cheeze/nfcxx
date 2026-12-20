# a self call of a name nothing defines is a NoMethodError when it runs, in a program that requires files (all compiled in)
require 'socket'
class Sock
  def fam(buf, exception: true); syswrite_nonblock(buf); end
end
Sock.new.fam("x")
