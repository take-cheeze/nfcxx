# Rescue gaps (mrb_lower.cpp's errinfo pushes and pops, and Module#name): Class#name for builtin, nested and user classes, $! in a
# rescue clause (the rescued exception, nil after it), a bare raise in a method or block that a clause calls (it re-raises $!),
# and the encoding errors' exact messages. Each form prints its outcome; the program ends with 0.
class GapError < StandardError
end

class Outer
  class Inner < StandardError
  end
end

module Gap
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
    raise GapError, "gap" if kind == "gap"
    raise Outer::Inner, "inner" if kind == "inner"
    kind
  end

  # $! is the rescued exception inside the clause
  def self.dollar(kind)
    Gap.arg_raise(kind)
  rescue => e
    "#{$!.class}: #{$!.message}"
  end

  # $! is nil again after the clause, and in a method that no clause calls
  def self.after(kind)
    Gap.arg_raise(kind)
  rescue ArgumentError
    "in #{$!.message}"
  end

  def self.nil_after
    Gap.arg_raise("arg") rescue "rescued"
    $!.nil?
  end

  # the rescue modifier reads $!
  def self.modifier(kind)
    Gap.arg_raise(kind) rescue $!.message
  end

  # a bare raise in a method that the clause calls re-raises $!
  def self.reraiser
    raise
  end

  def self.via_clause(kind)
    Gap.arg_raise(kind)
  rescue ArgumentError
    Gap.reraiser
  end

  def self.outer_via(kind)
    Gap.via_clause(kind)
  rescue => e
    "outer #{e.class}: #{e.message}"
  end

  # a bare raise in a block that the clause calls re-raises $!
  def self.block_raise(kind)
    Gap.arg_raise(kind)
  rescue GapError
    [1].each { raise }
    "not reached"
  end

  def self.outer_block(kind)
    Gap.block_raise(kind)
  rescue => e
    "block outer #{e.class}: #{e.message}"
  end

  # $! is still the clause's exception after a method it calls has rescued another error
  def self.nested_call(kind)
    Gap.arg_raise(kind)
  rescue ArgumentError
    inner = Gap.dollar("gap")
    "clause #{$!.message} then #{inner}"
  end

  # a return from a clause pops $!
  def self.return_in_clause(kind)
    Gap.arg_raise(kind)
  rescue ArgumentError
    return "early #{$!.message}"
  end

  # a jump out of a clause in a block pops $!
  def self.loop_break
    out = []
    [1, 2, 3].each do |i|
      begin
        raise GapError, "loop" if i == 2
        out << "i#{i}"
      rescue GapError
        out << "rescued #{$!.message}"
        break
      end
    end
    out.join(",") + " after=#{$!.nil?}"
  end

  # Class#name of the rescued exception
  def self.class_name(kind)
    Gap.arg_raise(kind)
  rescue => e
    e.class.name
  end

  # the encoding errors' messages
  def self.undef_message
    Gap.undef_raise
  rescue Encoding::UndefinedConversionError => e
    e.message
  end

  def self.invalid_message
    Gap.invalid_raise
  rescue Encoding::InvalidByteSequenceError => e
    e.message
  end

  def self.us_high
    "\xFF".force_encoding("US-ASCII").encode("UTF-8")
  rescue => e
    e.message
  end

  def self.utf8_lone
    "x\x80".force_encoding("UTF-8").encode("US-ASCII")
  rescue => e
    e.message
  end

  def self.binary_to_utf8
    "é".b.encode("UTF-8")
  rescue => e
    e.message
  end

  def self.binary_to_ascii
    "é".b.encode("US-ASCII")
  rescue => e
    e.message
  end

  def self.undef_binary
    "é".encode("BINARY")
  rescue => e
    e.message
  end

  def self.compat_left
    "é" + "é".b
  rescue => e
    e.message
  end

  def self.compat_right
    "é".b + "é"
  rescue => e
    e.message
  end
end

puts "before: " + Gap.nil_after.to_s
puts "dollar: " + Gap.dollar("arg")
puts "dollar gap: " + Gap.dollar("gap")
puts "after: " + Gap.after("arg")
puts "nil after: " + Gap.nil_after.to_s
puts "modifier: " + Gap.modifier("arg")
puts "modifier ok: " + Gap.modifier("fine").to_s
puts "outer via: " + Gap.outer_via("arg")
puts "outer via ok: " + Gap.outer_via("fine")
puts "outer block: " + Gap.outer_block("gap")
puts "nested call: " + Gap.nested_call("arg")
puts "return: " + Gap.return_in_clause("arg")
puts "return after: " + Gap.return_in_clause("fine").to_s
puts "loop: " + Gap.loop_break
puts "class name gap: " + Gap.class_name("gap")
puts "class name arg: " + Gap.class_name("arg")
puts "class name inner: " + Gap.class_name("inner")
puts "name plain: " + GapError.name
puts "name nested: " + Outer::Inner.name
puts "name builtin: " + ArgumentError.name
puts "name encoding: " + Encoding::UndefinedConversionError.name
puts "name frozen: " + GapError.name.frozen?.to_s
puts "undef: " + Gap.undef_message
puts "invalid: " + Gap.invalid_message
puts "us high: " + Gap.us_high
puts "utf8 lone: " + Gap.utf8_lone
puts "binary utf8: " + Gap.binary_to_utf8
puts "binary ascii: " + Gap.binary_to_ascii
puts "undef binary: " + Gap.undef_binary
puts "compat left: " + Gap.compat_left
puts "compat right: " + Gap.compat_right
puts "top: " + $!.nil?.to_s
0
