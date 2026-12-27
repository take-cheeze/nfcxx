# more patterns than the runtime keeps compiled: those still held match on, the others are compiled again when they come back
held = {}
hits = 0
7000.times do |i|
  r = /\Ak#{i}(x+)\z/
  held[i] = r if i % 500 == 0
  hits += 1 if "k#{i}xx" =~ r && $1 == "xx"
end
p hits, held.size, held.all? { |i, r| r.match?("k#{i}x") && !r.match?("k#{i + 1}x") }
GC.start
again = 0
3.times { (0...7000).step(7) { |i| again += 1 if Regexp.new("\\Ak#{i}(x+)\\z").match("k#{i}xxx")[1].size == 3 } }
p again
p held[500] == /\Ak500(x+)\z/, held[500].source, held[6500].match("k6500xxxx")[1]
# many blocks and methods, asked for their arity
list = [proc { |a, b| }, proc { |a, b = 1, *c| }, lambda { |a, k:| }, proc { |&b| }, lambda { |a, b = 1, k: 2, **o| }]
p list.map { |x| x.arity }, list.map { |x| x.parameters }, method(:puts).arity
