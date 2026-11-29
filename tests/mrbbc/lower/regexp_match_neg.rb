# A negative index of a MatchData counts from its last group, and an index past the groups is nil.
m = /(c)(a)/.match("cat")
[m[-1], m[-3], m[-4], m[5], m.captures]
