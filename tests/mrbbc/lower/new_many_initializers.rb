# A new of a class read from a variable, in a program of many initializers: arguments, a block, keywords and a class with none.
class Init0
  attr_reader :v

  def initialize(a = 0)
    @v = a + 0
  end
end

class Init1
  attr_reader :v

  def initialize(a = 1)
    @v = a + 1
  end
end

class Init2
  attr_reader :v

  def initialize(a = 2)
    @v = a + 2
  end
end

class Init3
  attr_reader :v

  def initialize(a = 3)
    @v = a + 3
  end
end

class Init4
  attr_reader :v

  def initialize(a = 4)
    @v = a + 4
  end
end

class Init5
  attr_reader :v

  def initialize(a = 5)
    @v = a + 5
  end
end

class Init6
  attr_reader :v

  def initialize(a = 6)
    @v = a + 6
  end
end

class Init7
  attr_reader :v

  def initialize(a = 7)
    @v = a + 7
  end
end

class Init8
  attr_reader :v

  def initialize(a = 8)
    @v = a + 8
  end
end

class Init9
  attr_reader :v

  def initialize(a = 9)
    @v = a + 9
  end
end

class Init10
  attr_reader :v

  def initialize(a = 10)
    @v = a + 10
  end
end

class Init11
  attr_reader :v

  def initialize(a = 11)
    @v = a + 11
  end
end

class Init12
  attr_reader :v

  def initialize(a = 12)
    @v = a + 12
  end
end

class Init13
  attr_reader :v

  def initialize(a = 13)
    @v = a + 13
  end
end

class Init14
  attr_reader :v

  def initialize(a = 14)
    @v = a + 14
  end
end

class Init15
  attr_reader :v

  def initialize(a = 15)
    @v = a + 15
  end
end

class Init16
  attr_reader :v

  def initialize(a = 16)
    @v = a + 16
  end
end

class Init17
  attr_reader :v

  def initialize(a = 17)
    @v = a + 17
  end
end

class InitBlock
  attr_reader :v

  def initialize(a, k: 1)
    @v = [yield(a), k]
  end
end

class InitSub < Init3
  def initialize(a)
    super(a * 2)
  end
end

class InitNone
  def v
    :none
  end
end

def make(cls, *args)
  cls.new(*args).v
end

def make1(cls)
  cls.new(5).v
end
all = [Init0, Init1, Init2, Init3, Init4, Init5, Init6, Init7, Init8, Init9, Init10, Init11, Init12, Init13, Init14, Init15, Init16, Init17]
blk = InitBlock
err = begin
  make1(InitNone)
rescue ArgumentError
  :count
end
[all.map { |c| c.new.v }, all.map { |c| make1(c) }, make(InitSub, 4), make(InitNone), blk.new(2) { |x| x + 1 }.v, blk.new(2, k: 7) { |x| x }.v, err]
