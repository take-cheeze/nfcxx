# ENTER_INLINE: the registers past self and the arguments start as nil (the word of nil, which is not the zero word: that is
# false), so a local that no branch assigned reads nil.
def f(a)
  if a > 5
    x = 1
  end
  puts x.inspect
  puts x.nil?
  puts(x ? "set" : "unset")
end
f(1)
f(9)
