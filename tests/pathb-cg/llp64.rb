# frozen_string_literal: true

# The C of the tests is written for a `long` of 8 bytes: as a long long, for a compiler whose long has 4.
def llp64(text)
  text.lines.map do |l|
    next l if l.start_with?("#include")

    l.gsub(/\blong\b(?:\s+long\b|\s+double\b)?/) { |t| t == "long" ? "long long" : t }.gsub(/(%[-+ #0-9.]*)l([diuxX])/, '\1ll\2')
  end.join
end
