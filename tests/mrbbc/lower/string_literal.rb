# A String pattern matches its text literally, not as a Regexp: its metacharacters stand for themselves.
["a.b.c".gsub(".", "-"), "a+b".sub("+", "-"), "a\nb".gsub("\n", " "), "a.b".split(".")]
