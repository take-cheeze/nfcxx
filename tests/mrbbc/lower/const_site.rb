# CONST_SITE: a constant read in a lexical scope has a cell of its own that names the runtime's table entry. The program
# changes what each site must answer: the constant is set again, removed and set by const_set, a nearer scope takes the name,
# and a missing constant goes to const_missing every time.
module Deep
  LIMIT = 3
  class Box
    def limit = LIMIT
    def sum(n)
      t = 0
      i = 0
      while i < n
        t += LIMIT
        i += 1
      end
      t
    end
    def far = FAR
    def gone = (GONE rescue "no GONE")
  end
  def self.const_missing(name) = "missing #{name}"
end
FAR = :top
b = Deep::Box.new
p b.limit, b.sum(4), b.far, b.gone
Deep.send(:remove_const, :LIMIT)
Deep.const_set(:LIMIT, 5)
p b.limit, b.sum(4)
class Deep::Box
  LIMIT = 7
end
p b.limit, b.sum(4)
Deep::Box.send(:remove_const, :LIMIT)
p b.limit, b.sum(4)
module Deep
  FAR = :deep
end
p b.far
Deep.send(:remove_const, :FAR)
p b.far
Object.send(:remove_const, :FAR)
p((b.far rescue "raised"))
FAR = [1, 2]
p b.far, b.far.equal?(b.far)
%w[One Two].each_with_index { |n, i| Deep.const_set(n.upcase + "X", i) }
module Deep
  def self.pick(f) = f ? ONEX : TWOX
end
p Deep.pick(true), Deep.pick(false), Deep.pick(true)
0
