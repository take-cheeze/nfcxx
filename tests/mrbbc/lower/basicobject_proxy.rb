class Proxy < BasicObject
  def initialize(t) = @t = t
  def method_missing(n, *a, &b)
    if @t.respond_to?(n)
      @t.__send__(n, *a, &b)
    else
      super
    end
  end
  def respond_to_missing?(n, p = false) = @t.respond_to?(n, p)
end
pr = Proxy.new([3, 1, 2])
out = []
out << pr.class
out << (pr + [4])
out << pr[0]
out << (pr <=> [3, 1, 2])
out << (pr.send(:size))
out << pr.public_send(:first)
out << pr.size
out << pr.sort
out << pr.inspect
out << pr.to_s
out << (pr == [3, 1, 2])
out << pr.is_a?(Array)
out << pr.nil?
out << (pr.hash == [3, 1, 2].hash)
out << pr.map { |x| x * 2 }
out << Proxy.superclass
out << Proxy.ancestors
out << (pr.instance_eval { @t })
out << (pr.equal?(pr))
out << (!pr)
out << (pr != 1)
out << (pr.__id__ == pr.__id__)
begin
  pr.zork
rescue ::NoMethodError => e
  out << e.class
end
out << ::Kernel.is_a?(::Module)
out
