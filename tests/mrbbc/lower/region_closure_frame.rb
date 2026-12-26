# A closure made inside a begin/rescue region keeps the frame of the function it is in: the region runs in a function of its own,
# whose record is not the frame's. The frame is a method's, a block's, and a block's inside a block's.
class RcfStore
  attr_accessor :pre
  def initialize(name) = @name = name
  def namespace = @name + "!"
end

def rcf_churn(n)
  out = nil
  n.times { |i| out = [i, i.to_s * 3, [i, i, i, i, i, i, i, i, i, i, i]] }
  out.size
end

def rcf_method(store)
  begin
    redis = RcfStore.new("method")
    store.pre = Proc.new { redis.namespace }
  rescue ArgumentError
    nil
  end
end

def rcf_run = yield

def rcf_block(store)
  rcf_run do
    begin
      redis = RcfStore.new("block")
      store.pre = Proc.new { redis.namespace }
    rescue ArgumentError
      nil
    ensure
      store
    end
  end
end

def rcf_deep(store)
  outer = RcfStore.new("outer")
  rcf_run do
    mid = RcfStore.new("mid")
    rcf_run do
      begin
        begin
          redis = RcfStore.new("deep")
          store.pre = lambda { [redis, mid, outer].map { |r| r.namespace }.join(",") }
        rescue ArgumentError
          nil
        end
      rescue TypeError
        nil
      end
    end
  end
end

rcf_out = []
[:rcf_method, :rcf_block, :rcf_deep].each do |m|
  store = RcfStore.new("s")
  if m == :rcf_method
    rcf_method(store)
  elsif m == :rcf_block
    rcf_block(store)
  else
    rcf_deep(store)
  end
  GC.start
  rcf_churn(300)
  GC.start
  rcf_out << store.pre.call
end
rcf_out
