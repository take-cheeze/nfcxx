# Ractor (a forked process each, tests/mrbbc/runtime/ractor_prelude.rb): arguments, values, messages, ractors of a ractor,
# copies that stay the maker's, an error as RemoteError. CRuby before 3.5 names value take.
def result(r) = r.respond_to?(:value) ? r.value : r.take
def fib(n) = n < 2 ? n : fib(n - 1) + fib(n - 2)

$stdout.sync = true
puts "start"
rs = [20, 21, 22, 23].map { |n| Ractor.new(n) { |m| fib(m) } }
p rs.map { |r| result(r) }
echo = Ractor.new do
  total = 0
  while (m = Ractor.receive) != :stop
    total += m
  end
  [total, "done"]
end
1.upto(100) { |i| echo << i }
echo << :stop
p result(echo)
inner = Ractor.new(3) do |k|
  subs = k.times.map { |i| Ractor.new(i) { |j| j * j } }
  subs.sum { |s| s.respond_to?(:value) ? s.value : s.take }
end
p result(inner)
list = [1, 2, 3]
r = Ractor.new(list) { |a| a << 4; a.sum }
p result(r), list
p result(Ractor.new(name: "w") { puts "in ractor"; $stdout.flush; :ok })
STDERR.reopen(File::NULL)
bad = Ractor.new { raise ArgumentError, "boom" }
begin
  result(bad)
rescue Ractor::RemoteError => e
  p e.message, e.cause.message.end_with?("boom")
end
big = Ractor.new { (0...3000).map { |i| i.to_s.rjust(100, "0") } } # (more than a pipe holds)
p result(big).size, result(big).last.to_i
p "end"
