# Regexp#to_s ((?on-off:source)) and a Regexp interpolated into a String and into another pattern (RouteFormat's
# /\A#{RouteFormat.username}\z/); puts of a class
module Route
  def self.username = /[%\w.\-]+?/
end

def all
  out = [/a.b/i.to_s, /x/.to_s, /y/mix.to_s, /z/m.to_s, "<#{/q/x}>"]
  full = /\A#{Route.username}\z/
  out << full.source << %w[ada a.b a%20b no/slash].map { |n| n.match?(full) }
  puts StandardError, ArgumentError
  out
end

all
