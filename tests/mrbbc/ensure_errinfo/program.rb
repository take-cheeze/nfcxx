# $! in an ensure clause (mrb_lower.cpp's ensure pushes, mrbbc_ensure_enter): the pending exception while the ensure runs during
# an exception, nil while it runs without one, the enclosing rescue's exception from an ensure that a rescue clause calls, a return
# or a raise out of an ensure, and the pops after each. Each form prints what $! is inside the ensure; the program ends with 0
# (the last statement is a begin with an ensure that re-raises, so the program's one catch table is that ensure's).
class EnsureError < StandardError
end

module Ens
  def self.raiser(kind)
    raise ArgumentError, "bad" if kind == "arg"
    raise EnsureError, "custom" if kind == "custom"
    kind
  end

  # what $! is here: a method that the ensure clauses call sees the clause's $!, as the clause does
  def self.show
    e = $!
    e.nil? ? "nil" : e.class.name + " " + e.message
  end

  # the pending exception is $! in an ensure that runs during one; the value is the body's
  def self.plain(kind)
    Ens.raiser(kind)
    "value " + kind
  ensure
    puts "plain " + kind + ": " + Ens.show
  end

  # an ensure that runs without an exception sees nil
  def self.early
    return "early"
  ensure
    puts "early: " + Ens.show
  end

  # an ensure of a method that a rescue clause calls sees the clause's exception
  def self.normal(kind)
    Ens.raiser(kind)
    "normal " + kind
  ensure
    puts "normal: " + Ens.show
  end

  def self.inside_clause(kind)
    Ens.raiser(kind)
  rescue ArgumentError
    Ens.normal("ok")
  end

  # a return out of an ensure overrides the exception, and $! is nil again after the call
  def self.return_in_ensure(kind)
    Ens.raiser(kind)
    "body"
  ensure
    puts "return in ensure: " + Ens.show
    return "overridden"
  end

  # a raise out of an ensure replaces the pending exception
  def self.raise_in_ensure(kind)
    Ens.raiser(kind)
  ensure
    puts "raise in ensure: " + Ens.show
    raise EnsureError, "replaced"
  end

  def self.nil_after
    Ens.plain("custom") rescue "rescued"
    Ens.show
  end

  # one rescue per method (a method's catch table is its one clause)
  def self.replaced
    Ens.raise_in_ensure("arg")
  rescue EnsureError => e
    puts "6 got " + e.message + " then " + Ens.show
  end

  def self.plain_rescued
    puts "7 " + Ens.plain("arg")
  rescue ArgumentError => e
    puts "7 rescued " + e.message + " then " + Ens.show
  end

  def self.nested_rescue
    Ens.plain("custom")
  rescue EnsureError => e
    puts "10 inner " + e.message + " " + Ens.show
  end

  def self.run
    puts "1 " + Ens.plain("ok")
    puts "2 " + Ens.early
    puts "3 " + Ens.inside_clause("arg")
    puts "4 " + Ens.return_in_ensure("arg")
    puts "5 " + Ens.show
    Ens.replaced
    Ens.plain_rescued
    puts "8 " + Ens.nil_after
    puts "9 " + Ens.show
    Ens.nested_rescue
    puts "10 after " + Ens.show
  end
end

Ens.run

# the main program's ensure runs during the uncaught error, and its $! is that error
begin
  raise ArgumentError, "top"
ensure
  puts "11 main ensure: " + Ens.show
end
