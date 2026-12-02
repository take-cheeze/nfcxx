# Visibility fixtures: a private method called with an explicit receiver raises NoMethodError that a rescue takes, and
# attr_* after `private` define private accessors. Compared with CRuby.
class Vis
  def initialize
    @a = 1
  end

  private

  def hid
    1
  end

  attr_reader :secret

  public

  def open_val
    3
  end

  def try_hid
    begin
      Vis.new.hid
    rescue NoMethodError
      "rescued:hid"
    end
  end

  def try_secret
    begin
      Vis.new.secret
    rescue NoMethodError
      "rescued:secret"
    end
  end

  def try_public
    Vis.new.open_val
  end
end
