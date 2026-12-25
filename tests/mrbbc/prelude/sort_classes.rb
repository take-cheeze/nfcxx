# an Array of classes in the order of their own <=> (Rails::Railtie's), and of Module#<=>; Time.at through an alias
class Tie
  @@n = 0
  class << self
    attr_reader :load_index
    def inherited(sub)
      super
      sub.instance_variable_set(:@load_index, @@n -= 1)
    end
    def <=>(other) = load_index <=> other.load_index
    def subs = subclasses
  end
end
class A1 < Tie; end
class A2 < Tie; end
class A3 < A2; end
p [A1, A2, A3].sort, [A1, A3, A2].max, [A1, A3, A2].min, Tie.subs.sort
p [Integer, Object, Numeric].sort, [Object, Integer, Numeric].min
p [A2, A1, A3].sort_by { |c| c }, [[A2, 1], [A1, 2]].sort, (A1 <=> A2)
p [A2, A1, A3].min_by { |c| c }, [[1, 2], [0, 5]].min_by { |a| a }
class B1; def self.<=>(o) = super; end
class B2 < B1; end
p B1 <=> B2, [B1, B2].sort, B1 <=> 3, [A2, A2] <=> [A2, A1]
V = Struct.new(:v) do
  def <=>(o) = v <=> o.v
end
p [V.new(2), V.new(1)].sort_by { |v| v }.map(&:v), [V.new(2), V.new(1)].max_by { |v| v }.v
p [[V.new(2), 1], [V.new(1), 9], [V.new(1), 3]].sort.map { |x, n| [x.v, n] }, [[nil, 2], [nil, 1], [true, 0]].first(2).sort
begin; [String, Integer].sort; rescue ArgumentError => e; p e.message; end
class Time
  class << self
    def at_with(t, *args) = args.empty? ? at_without(t) : at_without(t, *args)
    ruby2_keywords :at_with
    alias_method :at_without, :at
    alias_method :at, :at_with
  end
end
p Time.at(0, 5, :nanosecond).nsec, Time.at(3, 5).usec, Time.at(7).to_i, Time.at(0, in: "+09:00").hour, Time.at(0, 1, :millisecond, in: "UTC").usec
