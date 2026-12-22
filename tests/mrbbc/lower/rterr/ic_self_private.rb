# A site that cached a public method still refuses another class's private one.
class Open
  def tag
    1
  end
end

class Shut
  private

  def tag
    2
  end
end

[Open.new, Open.new, Shut.new].each { |o| o.tag }
