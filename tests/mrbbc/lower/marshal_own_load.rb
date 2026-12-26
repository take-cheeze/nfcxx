# Marshal.load that the program defines over the core's by a way the lowering does not bind (define_singleton_method on
# another name of the module) is the one that runs, and may leave by a throw. dump, which it does not define, stays the core's.
def load(v) = [:object, v]
before = Marshal.load(Marshal.dump([1, :a]))
m = Marshal
m.define_singleton_method(:load) { |v| v == :out ? throw(:done, :thrown) : [:own, v] }
left = catch(:done) do
  Marshal.load(:out)
  :not_thrown
end
[before, Marshal.load("x"), left, Marshal.dump(1).bytes]
