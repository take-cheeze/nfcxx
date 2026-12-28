class SConstTarget
end

module SConstHost
  class << SConstTarget
    VALUE = 42
    def get_val
      VALUE
    end
  end
end

class UndefBox
  def gone
    1
  end

  def keep
    2
  end
end

def remove_gone(cls)
  cls.class_eval { undef gone }
end

remove_gone(UndefBox)

r = [SConstTarget.get_val, UndefBox.new.keep]
begin
  UndefBox.new.gone
rescue NoMethodError
  r << "undef_ok"
end
r
