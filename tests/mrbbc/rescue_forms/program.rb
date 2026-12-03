# Rescue forms (mrb_lower.cpp's protected regions): the bare `rescue => e`, multi-class clauses and a bare `raise` in a
# rescue clause, over the encoding errors and StandardError subclasses. Each form prints its outcome; the program ends
# with 0. The encoding errors' message text is CRuby's, so for those only the class is printed, and the message's presence.
class FormError < StandardError
end

class FormSub < FormError
end

module Forms
  def self.undef_raise
    "é".encode("US-ASCII")
    "none"
  end

  def self.invalid_raise
    "\xC3\xA9".force_encoding("US-ASCII").encode("UTF-8")
    "none"
  end

  def self.arg_raise(kind)
    raise ArgumentError, "bad argument" if kind == "arg"
    raise TypeError, "bad type" if kind == "type"
    raise FormSub, "sub" if kind == "sub"
    kind
  end

  # bare `rescue => e`: StandardError and its subclasses; e.message and e.class
  def self.bare_arg(kind)
    Forms.arg_raise(kind)
  rescue => e
    "#{e.class}: #{e.message}"
  end

  def self.bare_undef
    Forms.undef_raise
  rescue => e
    "#{e.class} message=#{e.message.length > 0 ? "set" : "empty"}"
  end

  def self.bare_invalid
    Forms.invalid_raise
  rescue => e
    "#{e.class} message=#{e.message.length > 0 ? "set" : "empty"}"
  end

  # an error that no clause lists passes the caller's clause
  def self.bare_through(kind)
    Forms.bare_arg(kind)
  rescue FormError
    "caller #{kind}"
  end

  # a bare `rescue => e` before a class-specific clause: the first matching clause takes the error
  def self.bare_then(kind)
    Forms.arg_raise(kind)
  rescue FormError => e
    "form #{e.class}"
  end

  # multi-class clauses
  def self.multi_arg(kind)
    Forms.arg_raise(kind)
  rescue ArgumentError, TypeError
    "arg or type"
  end

  def self.multi_bound(kind)
    Forms.arg_raise(kind)
  rescue ArgumentError, TypeError => e
    "#{e.class}: #{e.message}"
  end

  def self.multi_encoding
    Forms.undef_raise
  rescue Encoding::UndefinedConversionError, Encoding::InvalidByteSequenceError => e
    "encoding #{e.class}"
  end

  def self.multi_encoding_invalid
    Forms.invalid_raise
  rescue Encoding::UndefinedConversionError, Encoding::InvalidByteSequenceError => e
    "encoding #{e.class}"
  end

  # a multi-class clause that matches none of its classes passes the error on
  def self.multi_through(kind)
    Forms.arg_raise(kind)
  rescue Encoding::CompatibilityError, FormError
    "wrong"
  end

  # bare `raise` in a rescue clause re-raises the current exception
  def self.reraise_arg(kind)
    Forms.arg_raise(kind)
  rescue ArgumentError
    raise
  end

  def self.reraise_outer(kind)
    Forms.reraise_arg(kind)
  rescue ArgumentError => e
    "outer #{e.class}"
  end

  def self.reraise_bound(kind)
    Forms.arg_raise(kind)
  rescue => e
    raise
  end

  def self.reraise_wrap(kind)
    Forms.reraise_bound(kind)
  rescue TypeError => e
    "wrapped #{e.class}"
  end
end

puts "bare arg: " + Forms.bare_arg("arg")
puts "bare type: " + Forms.bare_arg("type")
puts "bare sub: " + Forms.bare_arg("sub")
puts "bare ok: " + Forms.bare_arg("ok")
puts "bare undef: " + Forms.bare_undef
puts "bare invalid: " + Forms.bare_invalid
puts "bare through: " + Forms.bare_through("sub")
puts "bare then: " + Forms.bare_then("sub")
puts "multi arg: " + Forms.multi_arg("arg")
puts "multi type: " + Forms.multi_arg("type")
puts "multi bound: " + Forms.multi_bound("type")
puts "multi undef: " + Forms.multi_encoding
puts "multi invalid: " + Forms.multi_encoding_invalid
puts "multi through: " + Forms.multi_through("sub")
puts "reraise: " + Forms.reraise_outer("arg")
puts "reraise bound: " + Forms.reraise_wrap("type")
puts "reraise ok: " + Forms.reraise_wrap("ok")

# a custom StandardError subclass with a message, a rescue modifier, `rescue Exception => e`, a rescue in a block and in the
# main program, and a bare raise inside a begin block nested in a rescue clause
class XErr < StandardError
end

module X
  def self.boom(kind)
    raise XErr, "custom" if kind == "x"
    raise ArgumentError, "arg" if kind == "a"
    "fine"
  end

  def self.modifier(kind)
    X.boom(kind) rescue "mod"
  end

  def self.exc_class(kind)
    X.boom(kind)
  rescue Exception => e
    "exc #{e.class}"
  end

  def self.named(kind)
    X.boom(kind)
  rescue XErr => e
    "named #{e.message}"
  end

  # a bare raise outside a rescue clause has no error to re-raise: RuntimeError
  def self.bare_no_error
    raise
  rescue => e
    "#{e.class}: #{e.message}"
  end

  def self.msg_of(kind)
    X.boom(kind)
  rescue => e
    e.message
  end
end

puts "modifier: " + X.modifier("a")
puts "exc: " + X.exc_class("x")
puts "named: " + X.named("x")
puts "bare outside: " + X.bare_no_error
puts "msg: " + X.msg_of("a")
puts "fine: " + X.msg_of("none")
[1, 2].each do |i|
  begin
    raise ArgumentError, "blk" if i == 2
    puts "block #{i}"
  rescue => e
    puts "block rescue #{e.class} #{e.message}"
  end
end
begin
  X.boom("a")
rescue => e
  puts "main #{e.class}"
end
0
