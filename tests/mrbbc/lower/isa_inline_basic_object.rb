# With a class under BasicObject alone, an instance of a program class may have no is_a?: ISA_INLINE leaves every program
# object to the runtime, which raises for that one.
class Bare < BasicObject
  def probe
    is_a?(::Array)
  rescue ::NoMethodError
    :no_is_a
  end
end
class Plain; end
def test(x) = [x.is_a?(Array), x.is_a?(String), x.kind_of?(Hash)]
[test([]), test("s"), test({}), test(1), test(Plain.new), Bare.new.probe, Array === Bare.new]
