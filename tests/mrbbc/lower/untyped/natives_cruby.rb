# The CRuby stand-ins of the natives in untyped.tsv (the C functions of the table's rows), so a program's expected value is
# CRuby's own run: run.sh loads this file before the program. Each returns what its C function in natives.c or natives_mrb.c
# returns.
class Vec
  def dot(o) = 1
  def len = 2
  private def secret = nil
end

class Calc
  def add(a, b) = a + b
  def scale(n = 1) = n * 2
  def flag(f) = f ? 1 : 0
  def half(x) = (x * 2).to_i
  def spread(*xs) = xs.size
  def each_blk(&b) = b ? 1 : 0
  def mismatch(a) = a
end
