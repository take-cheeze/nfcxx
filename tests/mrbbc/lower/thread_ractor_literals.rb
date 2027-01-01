# frozen_string_literal: true
# A frozen literal met first while a ThreadRactor runs (thread_ractor_basic.rb says how these run): the table of the
# process's literals is left alone then, and the thread keeps the String in a table of its own, so a literal in a lane's
# loop is one object and allocates once. The starting thread's goes at the last join, before it collects again; a literal
# met again after that is the process's. The .want is CRuby 4.0's run with Ractor and r.value in ThreadRactor's place.
def lit = "met in a lane"
def held = "met while a lane runs"
def passing = "met while a lane runs, and kept by nothing"
r = ThreadRactor.new { [lit.equal?(lit), lit.frozen?, lit, (1..300).map { lit }.uniq(&:object_id).size] }
slow = ThreadRactor.new { (1..20000).map { |i| i * 2 }.sum }
a = held
b = held
same = a.equal?(b)
size = passing.size
got = r.value
sum = slow.value
junk = (1..3000).map { |i| [i.to_s] }.size
GC.start
more = (1..3000).map { |i| "s#{i}" }.size
# (a second time with a lane running: the String of the first time went with nothing to keep it)
again = ThreadRactor.new { lit.size }
late = passing
late_size = again.value
c = held
[got, sum, same, size, a, c, c.equal?(held), late, late_size, passing, lit.equal?(lit), junk, more]
