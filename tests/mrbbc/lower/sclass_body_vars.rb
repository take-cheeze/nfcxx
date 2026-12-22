# Instance and class variables in a `class << self` body (the rss parser's, Rails'): an instance variable is the singleton
# class's, not the class's; a class variable is the class's own. The .want is CRuby's.
class P
  @@n = 1
  @z = :outer
  class << self
    @@seen = []
    @@n = @@n + 1
    @x = @y = nil
    @z = 5
    @z += 1
    C = [@z, @x, @y, @unset].freeze
    def seen = @@seen
    def peek = @z
    def c = C
  end
  def self.n = @@n
end
result = [P.n, P.seen, P.c, P.peek, P.class_variables.sort.map(&:to_s)]
result
