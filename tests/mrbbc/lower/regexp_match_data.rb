# MatchData: [] with an Integer index (a negative one counts from the end; a group that did not match is nil), captures,
# pre_match and post_match.
m = /(c)(a)?(x)?/.match("cat")
[m[0], m[1], m[2], m[3], m.captures.size, m.pre_match, m.post_match]
