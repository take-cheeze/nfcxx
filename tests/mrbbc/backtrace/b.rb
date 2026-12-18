puts "start"
begin
  Util.go(nil)
rescue NoMethodError
  puts "rescued"
end
Util.go(Job.new)
