class Stats
  def initialize = @n = 0
  attr_reader :n
  def bump = @n += 1
  public alias_method :reset, :initialize
  private attr_reader :hidden
  protected def prot = 1
end
s = Stats.new
s.bump
s.reset
p s.n, s.respond_to?(:hidden), s.respond_to?(:reset), s.respond_to?(:prot)
