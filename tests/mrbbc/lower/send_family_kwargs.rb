# send and public_send with keyword arguments: a literal name, a name known at run time, a `**h` splat and a splat of
# arguments with keywords
class Api
  def fetch(path, retries: 1, timeout: 5)
    [path, retries, timeout]
  end
  def opts(**kw)
    kw
  end
  def each_opt(a, k: 0)
    yield a + k
  end
end
a = Api.new
m = :fetch
h = {timeout: 9}
args = [:fetch, "/y"]
r = [a.public_send(:fetch, "/x", retries: 3), a.send(m, "/z", timeout: 1), a.public_send(m, "/w", **h)]
r << a.__send__(:opts, a: 1) << a.public_send(*args, retries: 2) << a.public_send(*args, **h) << a.send(:each_opt, 1, k: 2) { |v| v * 10 }
r
