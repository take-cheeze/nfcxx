# frozen_string_literal: true

# String#start_with? and Symbol#start_with? of a Regexp: a match at the first character, which sets $~
def upper?(s) = s.start_with?(/[A-Z]/)

p upper?("Ab"), upper?("aB"), "ab".start_with?("x", /a/), "xb".start_with?(/b/), "xb".start_with?(/\Ax/), :Sym.start_with?(/S/)
p "héllo wörld".start_with?(/(h)(?<rest>é)/), $~ && $~[:rest] == "é"
p "key: v".start_with?(/(\w+):/), $1, $~.pre_match, $~.post_match
p "nope".start_with?(/\d/), $~
helper = "admin"
helper = helper.capitalize unless helper.start_with?(/[A-Z]/)
p helper, "".start_with?(//)

class Prefix # (a program's method of the name)
  def start_with?(x) = x
end

p Prefix.new.start_with?(3), upper?("Zz"), %w[Ab cd].select { |s| s.start_with?(/[A-Z]/) }
