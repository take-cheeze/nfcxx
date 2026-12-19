require 'delegate'
class Wrapper < SimpleDelegator
  def extra = "extra:#{size}"
end
w = Wrapper.new([3, 1, 2])
puts w.size
puts w.sort.inspect
puts w.extra
puts w.map { |x| x * 2 }.inspect
puts w.__getobj__.inspect
w.__setobj__([9])
puts w.first
puts (w == [9])
puts w.respond_to?(:push)
puts w.respond_to?(:nope)
begin
  w.nope
rescue NoMethodError => e
  puts "NoMethodError"
end
puts w.is_a?(Wrapper)
puts w.class
puts w.inspect
puts w.to_s
puts w.frozen?
puts w.nil?
puts w.instance_of?(Wrapper)
puts w.tap { |x| x }.equal?(w)
puts w.send(:first)
puts w.public_send(:size)
puts (w != [9])
puts (!w)
puts w.eql?([9])
puts w.hash == [9].hash
sd = SimpleDelegator.new("text")
puts sd.upcase
puts sd.length
puts (sd + "!")
puts sd.__getobj__.equal?(sd.__getobj__)
