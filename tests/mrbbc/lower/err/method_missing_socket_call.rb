# A socket call the runtime lacks stays refused in a program with a method_missing.
class X
  def method_missing(n, *a, &b) = 1
  def respond_to_missing?(*) = true
end
def connect(sock) = sock.connect_nonblock(1, exception: false)
connect(X.new)
