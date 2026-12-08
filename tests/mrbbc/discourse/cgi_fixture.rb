# frozen_string_literal: true

# CGI.escape (the cgi/escape gem): every byte other than an ASCII letter, digit, '-', '.', '_' and '~' becomes %XX, and a
# space becomes '+'. tests/bc2cpp/mrbbc_discourse_rails.rb --activesupport
# runs the real CGI.escape in its place.
module CGI
  UNRESERVED = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._~"

  def self.escape(string)
    out = +""
    string.bytes.each do |b|
      if b == 32
        out << "+"
      elsif b < 128 && UNRESERVED.include?(b.chr)
        out << b.chr
      else
        hex = b.to_s(16).upcase
        out << "%" << (hex.length == 1 ? "0#{hex}" : hex)
      end
    end
    out
  end
end
