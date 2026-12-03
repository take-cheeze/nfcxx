# A method-level rescue whose body has inline begin/rescue expressions: the inner regions nest inside the method's region.
# Raises at each level are caught by the innermost rescue that matches; an unmatched class goes to the method's rescue.
class Inner < StandardError; end
class Outer < StandardError; end
def nested(x)
  a = begin
    raise Inner if x == 1
    raise Outer if x == 2
    10
  rescue Inner => e
    20
  end
  b = begin
    raise Outer if x == 3
    30
  rescue Inner => e
    40
  end
  a + b
rescue Outer => e
  500
end
out = [nested(0), nested(1), nested(2), nested(3)]
out
