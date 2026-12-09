# Regexp.last_match and last_match(n): the last match ($~) and its groups, after =~, match, String#[] and in a gsub block
def codes(text)
  text.gsub(/:([a-z]+)(?::(t\d))?:/) do |code|
    name = Regexp.last_match(1)
    tone = Regexp.last_match(2)
    "<#{name}#{tone ? "/#{tone}" : ''}=#{code}>"
  end
end

puts codes('a :smile: b :wave:t2: c ::')
'key=value' =~ /(\w+)=(\w+)/
puts Regexp.last_match(0), Regexp.last_match(1), Regexp.last_match(2), Regexp.last_match(3).inspect
puts Regexp.last_match.pre_match.inspect, Regexp.last_match.post_match.inspect
'nothing' =~ /zzz/
puts Regexp.last_match.inspect, Regexp.last_match(1).inspect
'x1y2'[/(\d)y(\d)/]
puts Regexp.last_match(2)
Regexp.last_match(1)
