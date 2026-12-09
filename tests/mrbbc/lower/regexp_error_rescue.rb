# RegexpError: Regexp.new of a pattern that does not compile raises it; rescue by the class, as a StandardError and in a
# block rescue (the message is mruby-onig's, which mruby's and the runtime's share)
def compiles?(src)
  Regexp.new(src)
  true
rescue RegexpError => e
  puts "#{src}: #{e.class}: #{e.message}"
  false
end

puts ['(unclosed', 'ok', '[z-a]', 'a{2,1}', 'a)', '\\d+'].map { |s| compiles?(s) }.inspect
all = %w[a *b c].all? do |r|
  Regexp.new(r)
rescue RegexpError => e
  puts "stop at #{r} #{e.is_a?(StandardError)}"
  false
end
puts all
begin
  Regexp.new('(')
rescue StandardError => e
  puts "#{e.class} #{RegexpError.superclass} #{e.is_a?(RegexpError)}"
end
all
