# to_enum(:m, args).each { } and enum_for: the each calls m with the block, so it yields what m yields and its value is m's
# return value (CRuby's Enumerator#each; the pinned mruby's to_enum is an Enumerator too, but this keeps CRuby's run).
class Gen
  attr_reader :log

  def initialize
    @log = []
  end

  def items(a, b)
    yield a
    yield b, a
    :done
  end

  def each
    return to_enum unless block_given?
    yield 1
    yield 2
    @log.size
  end

  def run = to_enum(:items, 1, 2).each { |*v| @log << v }
  def run_break = enum_for(:items, 3, 4).each { |x, y| break [x, y] if y }
  def run_default = to_enum.each { |v| @log << v * 10 }
  def collected = to_enum(:items, 5, 6).to_a
end

g = Gen.new
[g.run, g.run_break, g.run_default, g.log, g.each.to_a, g.collected]
