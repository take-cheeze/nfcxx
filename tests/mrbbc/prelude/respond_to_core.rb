# frozen_string_literal: true

# respond_to? of core values: every public name of the class, and false for others' names
names = %i[to_sym to_proc size length first last push each map keys merge upcase call name end_with? succ times round min max
           begin exclude_end? step match named_captures source options numerator add include? empty? to_a to_h to_str to_s nil?
           members message sub =~ <=> + % [] []= puts nothing_at_all]
values = [:sym, 1, 2**80, 1.5, 1..3, "a", [1], { a: 1 }, nil, true, /a/, "ab".match(/a/), Struct.new(:first, :zip2).new(1, 2),
          Set[1], 1r, RuntimeError.new("x"), KeyError.new("x")]
values.each { |v| p [v.is_a?(Struct) ? :struct : v.class, names.select { |n| v.respond_to?(n) }] }
class Hooked < Hash
  def respond_to_missing?(name, all) = name == :nothing_at_all
end
p names.select { |n| Hooked.new.respond_to?(n) }
p :a.respond_to?(:puts, true), 1.respond_to?(:puts)
class Plain
  def respond_to_missing?(name, all) = name == :call
  undef_method :inspect
end
class Few < Array
  undef_method :push
end
p Plain.new.respond_to?(:to_s), Plain.new.respond_to?(:inspect), Plain.new.respond_to?(:call), Plain.new.respond_to?(:puts)
p Few.new.respond_to?(:push), Few.new.respond_to?(:pop)
io = %i[write close path sync= fileno stat read each_line nothing_at_all]
[$stdout, STDERR, File, Dir, IO, Time, Time.now, Kernel, Struct, Process].each { |v| p io.select { |n| v.respond_to?(n) } }
p File.respond_to?(:join), Time.respond_to?(:at), Regexp.respond_to?(:escape), Plain.respond_to?(:join), Process.respond_to?(:clock_gettime)
def own_method = 1
p [proc {}, method(:own_method), Integer.instance_method(:to_f)].map { |v| %i[empty? call to_proc curry owner bind arity size name].map { |m| v.respond_to?(m) } }
