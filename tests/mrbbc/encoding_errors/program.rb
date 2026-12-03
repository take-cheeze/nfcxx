# Encoding conversion errors are builtin classes that rescue matches (CRuby 4.0.6's hierarchy: UndefinedConversionError,
# InvalidByteSequenceError and CompatibilityError are EncodingError subclasses). Each error is rescued by its own class, by
# EncodingError and by StandardError; a clause for another class lets it through to the next clause up.
module EncProbe
  # the raises: one error each, with no rescue here
  def self.undef_raise
    "é".encode("US-ASCII")
    "none"
  end

  def self.invalid_raise
    "\xC3\xA9".force_encoding("US-ASCII").encode("UTF-8")
    "none"
  end

  def self.compat_raise
    "é" + "é".b
    "none"
  end

  # rescued by its own class
  def self.undef_own
    EncProbe.undef_raise
  rescue Encoding::UndefinedConversionError
    "own"
  end

  def self.invalid_own
    EncProbe.invalid_raise
  rescue Encoding::InvalidByteSequenceError
    "own"
  end

  def self.compat_own
    EncProbe.compat_raise
  rescue Encoding::CompatibilityError
    "own"
  end

  # rescued by EncodingError
  def self.undef_base
    EncProbe.undef_raise
  rescue EncodingError
    "base"
  end

  def self.invalid_base
    EncProbe.invalid_raise
  rescue EncodingError
    "base"
  end

  def self.compat_base
    EncProbe.compat_raise
  rescue EncodingError
    "base"
  end

  # rescued by StandardError
  def self.undef_std
    EncProbe.undef_raise
  rescue StandardError
    "std"
  end

  def self.invalid_std
    EncProbe.invalid_raise
  rescue StandardError
    "std"
  end

  def self.compat_std
    EncProbe.compat_raise
  rescue StandardError
    "std"
  end

  # a clause for another encoding error class: the error is not matched here and reaches the clause of the caller
  def self.undef_wrong
    EncProbe.undef_raise
  rescue Encoding::CompatibilityError
    "wrong"
  end

  def self.undef_through
    EncProbe.undef_wrong
  rescue EncodingError
    "through"
  end

  # the messages of the rescued errors: CRuby's exact text for these forms
  def self.undef_message
    EncProbe.undef_raise
  rescue Encoding::UndefinedConversionError => e
    e.message
  end

  def self.invalid_message
    EncProbe.invalid_raise
  rescue Encoding::InvalidByteSequenceError => e
    e.message
  end

  def self.compat_message
    EncProbe.compat_raise
  rescue Encoding::CompatibilityError => e
    e.message
  end

  def self.high_message
    "\xFF".force_encoding("US-ASCII").encode("UTF-8")
  rescue EncodingError => e
    e.message
  end

  def self.code_point_message
    "a\u{1F600}".encode("US-ASCII")
  rescue EncodingError => e
    e.message
  end

  def self.binary_message
    "\xC3".b.encode("UTF-8")
  rescue EncodingError => e
    e.message
  end

  def self.lone_message
    "x\x80".force_encoding("UTF-8").encode("US-ASCII")
  rescue EncodingError => e
    e.message
  end

  # the texts of invalid UTF-8: a sequence the string ends inside (incomplete), or a lead byte and the subpart it takes,
  # followed by the byte that broke it (dumped as String#dump dumps it); a lone byte no sequence starts with has none
  def self.invalid_text(bytes)
    bytes.b.force_encoding("UTF-8").encode("US-ASCII")
    "none"
  rescue Encoding::InvalidByteSequenceError => e
    e.message
  end

  # the class names of the rescued errors (Class#name, frozen)
  def self.undef_name
    EncProbe.undef_raise
  rescue => e
    e.class.name
  end
end

puts "own undef: " + EncProbe.undef_own
puts "own invalid: " + EncProbe.invalid_own
puts "own compat: " + EncProbe.compat_own
puts "base undef: " + EncProbe.undef_base
puts "base invalid: " + EncProbe.invalid_base
puts "base compat: " + EncProbe.compat_base
puts "std undef: " + EncProbe.undef_std
puts "std invalid: " + EncProbe.invalid_std
puts "std compat: " + EncProbe.compat_std
puts "through: " + EncProbe.undef_through
puts "message: " + EncProbe.undef_message
puts "invalid message: " + EncProbe.invalid_message
puts "compat message: " + EncProbe.compat_message
puts "high message: " + EncProbe.high_message
puts "code point message: " + EncProbe.code_point_message
puts "binary message: " + EncProbe.binary_message
puts "lone message: " + EncProbe.lone_message
puts "name: " + EncProbe.undef_name
puts "invalid incomplete: " + EncProbe.invalid_text("\xE3\x81")
puts "invalid incomplete after ascii: " + EncProbe.invalid_text("A\xE3\x81")
puts "invalid incomplete one byte: " + EncProbe.invalid_text("\xE3")
puts "invalid incomplete four: " + EncProbe.invalid_text("\xF0\x9F\x98")
puts "invalid followed: " + EncProbe.invalid_text("\xE3\x81\x41")
puts "invalid followed by lead: " + EncProbe.invalid_text("\xE3\x81\xE3\x81")
puts "invalid followed by newline: " + EncProbe.invalid_text("\xE3\x81\n")
puts "invalid followed by quote: " + EncProbe.invalid_text("\xE3\x81\"")
puts "invalid followed by control: " + EncProbe.invalid_text("\xE3\x81\x01")
puts "invalid followed by surrogate: " + EncProbe.invalid_text("\xED\xA0\x80")
puts "invalid followed by overlong: " + EncProbe.invalid_text("\xE0\x80")
puts "invalid followed by f4: " + EncProbe.invalid_text("\xF4\x41")
puts "invalid lone lead: " + EncProbe.invalid_text("\xC0\x41")
puts "invalid lone byte: " + EncProbe.invalid_text("\xFF")
puts "no error: " + ("a".encode("US-ASCII") + "b").encoding.name
0
