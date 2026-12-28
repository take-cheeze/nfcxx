# CASE_GUARD: a program that gives == to a module and defines names at run time, so that nothing proves the === of a literal
# the core's: a `when` of a literal and x == :name are tested in place while the runtime sees no == or === of the program's on
# the literals' classes, and call it from the moment there is one.
module Same
  def ==(other) = other.is_a?(Same)
end

class Own
  include Same
end

class Any
  def ==(_other) = true
end

def pick(v)
  case v
  when :a then 1
  when "a" then 2
  when 1 then 3
  when nil then 4
  when true then 5
  when false then 6
  when "long text", :b then 7
  else 8
  end
end

def sym(v) = [v == :a, v != :a]

SUBJECTS = [:a, :b, :c, "a", "b", "long text", 1, 2, 1.0, 2**70, nil, true, false, [], {}, Own.new, Any.new]

def round = SUBJECTS.map { |v| pick(v) } + SUBJECTS.map { |v| sym(v) }

out = [round, round]

class String
  def unrelated = 1
end
out << round

[:unrelated2, :===].each do |name|
  Symbol.send(:define_method, name) { |other| other == 2 || other == :c }
end
out << round

class Integer
  alias_method :was_eqq, :===
  def ===(other) = other == "b" || was_eqq(other)
end
out << round

class NilClass
  def ===(other) = other == []
end
out << round
out
