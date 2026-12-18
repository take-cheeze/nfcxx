# A self call of a name only an unrelated class defines stays a lookup, and raises.
class Has
  def only_here
    1
  end
end

class Lacks < StandardError
  def call_it
    only_here
  end
end

Lacks.new.call_it
