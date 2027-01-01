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
# ports in messages: to a ractor made before them, home again, in Arrays and Hashes, many times over
# a ractor made before any of the ports it is sent
worker = Ractor.new do
  while (job = Ractor.receive) != :stop
    n, reply = job[:n], job[:reply]
    reply << n * n
  end
  :done
end
ports = 3.times.map { Ractor::Port.new }
ports.each_with_index { |port, i| worker << { n: i + 2, reply: port } }
p ports.map(&:receive)
# a ractor's own port, sent back to its maker; ports in an Array; a port that comes home is itself
boss = Ractor::Port.new
child = Ractor.new(boss) do |out|
  mine = Ractor::Port.new
  out << [mine, out, "x" * 200_000]
  mine.receive + 1
end
theirs, home, big = boss.receive
p home == boss, theirs == boss, big.size
theirs << 41
p child.value
# many messages that carry ports do not use up descriptors
600.times do
  worker << { n: 1, reply: boss }
  boss.receive
end
p :many
# a port handed from ractor to ractor
a = Ractor.new { Ractor.receive << "hello" }
b = Ractor.new { to, through = Ractor.receive; to << through; :passed }
last = Ractor::Port.new
b << [a.default_port, last]
p last.receive, b.value
worker << :stop
p worker.value
p :end
