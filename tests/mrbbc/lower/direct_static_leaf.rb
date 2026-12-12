# A self call of a name the program defines once in its class: bound direct (--direct-static-sends).
class DirectLeaf
  def half(x)
    x / 2
  end

  def quarter(x)
    half(half(x))
  end
end

DirectLeaf.new.quarter(40)
