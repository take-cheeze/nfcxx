# The empty String splits to nothing, and an empty match in the middle of a field steps over one character.
["".split(/,/), "abc".split(/b*/), ",a".split(/,/), "a b  c".split(/\s/), "a,b".split(",")]
