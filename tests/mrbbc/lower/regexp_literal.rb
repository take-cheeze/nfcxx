# A regex literal is a Regexp.new of its source with the flags of its letters.
r = /h(e)llo/i
s = /a\/b/
t = /x/mx
[r.source, s, t]
