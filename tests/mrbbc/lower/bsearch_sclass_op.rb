# bsearch (Array & Range), operator =~ TDEF, sclass prepend/remove_method, and Module#remove_const

module PreMod
  def tag
    :from_pre
  end
end

class Box
  TEMP_CONST = 99
  remove_const :TEMP_CONST

  def initialize(v)
    @v = v
  end

  def =~(other)
    @v == other
  end

  class << self
    prepend PreMod

    def doomed
      :bye
    end
    remove_method :doomed
  end
  def self.drop_extra
    remove_const(:EXTRA)
  end
end

Box::EXTRA = 123
removed_val = Box.drop_extra
const_err = begin
  Box::TEMP_CONST
rescue NameError
  :no_const
end

rm_err = begin
  Box.doomed
rescue NoMethodError
  :no_meth
end

b = Box.new(7)
ary = [1, 4, 7, 10, 15]
[ary.bsearch { |x| x >= 6 }, ary.bsearch { |x| x >= 100 }, ary.bsearch { |x| 10 <=> x }, (1..100).bsearch { |x| x * x >= 50 }, (1...10).bsearch { |x| x >= 10 }, (b =~ 7), (b =~ 8), Box.tag, rm_err, removed_val, const_err]
