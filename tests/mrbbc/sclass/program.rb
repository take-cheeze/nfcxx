# class << self fixtures: singleton methods defined in a singleton-class body, compared with CRuby.
class Cfg
  class << self
    def make(x)
      x + 1
    end

    def twice(x)
      make(make(x))
    end

    def early(x)
      return "neg" if x < 0
      "pos"
    end
  end

  def inst(x)
    x * 10
  end
end
