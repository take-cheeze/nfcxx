binary = "\xff".b.freeze
ascii = 'a'.force_encoding('US-ASCII')
[String.new(binary).encoding == binary.encoding, String.new(ascii).encoding == ascii.encoding]
