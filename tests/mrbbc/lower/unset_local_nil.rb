# A local that no path assigns before it is read is nil, not the zero word (false in the word layouts since false became
# CRuby's 0): the registers after self and the arguments start as nil, in ENTER_INLINE's stores too (Discourse's
# GithubBody#compute_body returns [body, excerpt] with excerpt unset).
def cb(body)
  if body
    if body.length > 3
      ex = body[3..]
    end
  end
  [body, ex]
end
def two(a)
  if a
    b = 1
  end
  [a, b, b.nil?, b.inspect]
end
[cb(nil), cb("ab"), cb("abcdef"), two(nil), two(true)]
