# --no-static-const --no-closed-consts (const_cache_sites.flags): every constant read is the runtime's, and the read by
# symbol index (mrbbc_getconst_i, mrbbc_getconst_lex_i, mrbbc_getmcnst_i) finds the cache's hit itself. A hit must end with
# what ends the cache: a constant set again, one defined in a nearer scope later, one removed, a class reopened, and
# const_missing's answer, which is never kept.
TOP = 1
module Outer
  LIMIT = 10
  class Inner
    STEP = 2
    def self.lex = [STEP, LIMIT, TOP]
    def self.scoped = [Outer::LIMIT, Outer::Inner::STEP, ::TOP]
    def self.late = LATE
    def self.cls = [Inner.name, Outer.name]
    def self.const_missing(name) = name == :LATE ? ($asked += 1; :"asked#{$asked}") : raise(NameError, "no #{name}")
  end
end
$asked = 0
def top = TOP
out = []
3.times { out << [Outer::Inner.lex, Outer::Inner.scoped, Outer::Inner.cls, top] }
out << [Outer::Inner.late, Outer::Inner.late]
module Outer
  LATE = :defined
  class Inner
    LIMIT = 20
    TOP = 30
  end
end
2.times { out << [Outer::Inner.lex, Outer::Inner.scoped, Outer::Inner.late, top] }
Outer::Inner.send(:remove_const, :LIMIT)
Outer.send(:remove_const, :LIMIT)
Outer.const_set(:LIMIT, 11)
Object.send(:remove_const, :TOP)
TOP = 2
2.times { out << [Outer::Inner.lex, Outer::Inner.scoped, top] }
out << (begin; Outer::Inner::NOPE; rescue NameError => e; e.class; end)
out << $asked
out
