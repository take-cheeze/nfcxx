# StopIteration is a builtin class (an IndexError): the error of next past the end, rescued by its name or by a bare rescue.
# Its result is the value of the producer, which loop gives.
class Sub < StopIteration; end

class Holder
  def result = :mine
  def cause = :held
end

class Other
  def run = result
  def result = 5
  def cause = 6
end

def gen
  return to_enum(:gen) unless block_given?
  yield 1
  :done
end

o = []
e = [1, 2].each
2.times { e.next }
o << (begin; e.next; rescue StopIteration => x; [x.message, x.result, x.class]; end)
o << (begin; e.next; rescue => x; x.class; end) << (begin; e.next; rescue IndexError; :index; end)
o << (begin; e.peek; rescue StopIteration => x; x.result; end)
e.rewind
seen = []
o << loop { seen << e.next } << seen
o << loop { raise StopIteration } << loop { raise Sub, "s" } << loop { break 3 }
g = gen
o << loop { g.next }
s = (begin; g.next; rescue StopIteration => x; x; end)
o << s.result << StopIteration.new.cause << s.inspect << Holder.new.result << Holder.new.cause << Other.new.run << Other.new.cause
o << s.respond_to?(:result) << 3.respond_to?(:result) << StopIteration.method_defined?(:result)
o << StopIteration.superclass << StopIteration.ancestors.include?(StandardError)
o << StopIteration.new("m").message << StopIteration.new.result
o
