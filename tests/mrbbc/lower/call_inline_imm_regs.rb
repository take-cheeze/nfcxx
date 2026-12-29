# CALL_INLINE: a method with fewer registers than its caller, inlined, whose `+ 1` keeps the runtime's path: the operand of
# that path is the immediate's slot, no register, and asking which register it is must stay inside the inlined method's
# register map (the lowering read past its end; an address sanitizer build of mrbbc_lower shows it).
def inc(x) = x + 1
def run(a, b, c) = [inc(a), b, c]
run(1, 2, 3)
