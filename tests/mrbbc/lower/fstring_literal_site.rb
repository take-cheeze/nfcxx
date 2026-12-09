# frozen_string_literal: true
# A frozen literal is one object per site, as CRuby's (the runtime makes it once); a dup is a new, unfrozen String, and the
# literal's bytes stay as they were.
a = []
3.times { a << "lit" }
b = a[0].dup
b << "!"
[a[0].equal?(a[1]), a[1].equal?(a[2]), a.all? { |x| x.frozen? }, b, b.frozen?, a[2], "lit" == a[0]]
