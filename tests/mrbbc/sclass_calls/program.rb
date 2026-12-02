# class << self calls on self: attr_reader, attr_writer and attr_accessor of symbols, and private or public with no
# arguments, on a class (Cfg, Sub, Leak, Redef) and on an object (obj). Compared with CRuby through entry.rb.
class Cfg
  class << self
    attr_accessor :level
    attr_reader :name_of
    attr_writer :tag
    attr_accessor :a, :b

    def tag_value
      @tag
    end

    def pair
      [a, b].inspect
    end

    private

    attr_accessor :secret

    def hidden
      1
    end

    public

    def shown
      hidden + 1
    end

    def store(v)
      @secret = v
    end

    def peek
      secret
    end
  end
end

class Sub < Cfg
end

class Redef
  class << self
    attr_reader :v

    def v
      99
    end
  end
end

class Leak
  class << self
    private
  end

  def inst
    8
  end
end

class Plain
  def inst
    5
  end
end

obj = Plain.new
class << obj
  attr_accessor :q

  private

  def pv
    9
  end

  public

  def pub
    pv + 1
  end
end
