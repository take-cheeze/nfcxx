# Ractor::Port (several writers, long messages), Ractor.select, messages to and between ractors, Ractor[], names. The
# reference needs CRuby 3.5 or later (Ractor::Port): under an older one this file checks nothing and is not built.
$stdout.sync = true
def result(r) = r.value
# ports: many writers, one reader
port = Ractor::Port.new
workers = 4.times.map do |w|
  Ractor.new(port, w) do |out, me|
    50.times { |i| out << [me, i, "x" * 10_000] }
    me * 10
  end
end
got = 200.times.map { port.receive }
p got.size, got.map { |w, i, s| w * 100 + i + s.size }.sum
p workers.map { |r| result(r) }
# select on ports and ractors
a = Ractor::Port.new
b = Ractor.new(a) do |out|
  out << :first
  n = Ractor.receive
  n + 1
end
src, v = Ractor.select(a, b)
p src == a, v
b << 41
src, v = Ractor.select(a, b)
p src == b, v
# messages to the main ractor, and between ractors
sink = Ractor.new { [Ractor.receive, Ractor.receive].sum }
Ractor.new(sink) { |s| s << 1 }.join
sink << 2
p result(sink)
Ractor.new(Ractor.current) { |m| m << "to main" }.join
p Ractor.receive
p Ractor.current == Ractor.main
q = Ractor.new(name: "w") do
  Ractor[:k] = 5
  [Ractor.current.name, Ractor[:k], Ractor.main == Ractor.current]
end
p result(q), Ractor[:k]
STDERR.reopen(File::NULL)
bad = Ractor.new { raise "boom" }
begin
  Ractor.select(bad)
rescue Ractor::RemoteError => e
  p e.ractor == bad, e.cause.message.end_with?("boom")
end
# (a ractor still waiting when the program ends does not outlive it)
Ractor.new { Ractor.receive }
p :end
