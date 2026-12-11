# The program side of the one-character punctuation IDs test (idpunct.c, whose Init_idpunct runs before this). The C methods
# call rb_funcall with '-', '+' and '<' as IDs, and name them with rb_id2name and rb_id2sym.

def show(label)
  value = yield
  puts "#{label}: #{value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

class Vec
  attr_reader :v

  def initialize(v)
    @v = v
  end

  def -(other)
    Vec.new(@v - other.v)
  end

  def +(other)
    Vec.new(@v + other.v)
  end

  def <(other)
    @v < other.v
  end
end

show('minus ints') { IdPunct.minus(5, 2) }
show('plus ints') { IdPunct.plus(5, 2) }
show('lt ints') { IdPunct.lt(5, 2) }
show('minus vec') { IdPunct.minus(Vec.new(5), Vec.new(2)).v }
show('plus vec') { IdPunct.plus(Vec.new(5), Vec.new(2)).v }
show('lt vec') { IdPunct.lt(Vec.new(1), Vec.new(2)) }
show('minus str') do
  IdPunct.minus('a', 'b')
rescue NoMethodError => e
  e.class # the message's wording differs between the two (the layer's NoMethodError text), so only the class is compared
end
show('names') { IdPunct.names }
show('syms') { IdPunct.syms }
show('ids') { IdPunct.ids }
