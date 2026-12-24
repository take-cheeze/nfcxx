# methods the runtime looks up by name, and private ones, that are not the last of their class
class Pair
  def coerce(o) = [o, 10]
  def zed = 0
end

class Open
  def tag = 1
  def hid = 1
  def zed = 0
end

class Shut
  private
  def tag = 2
  def zed = 0
  protected
  def hid = 2
  def last = 0
end

def errors
  [Open.new, Shut.new].map do |o|
    yield o
  rescue NoMethodError => e
    e.message.split(" called").first.tr("`", "'")
  end
end
[5 + Pair.new, errors { |o| o.tag }, errors { |o| o.hid }]
