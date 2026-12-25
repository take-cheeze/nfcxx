# frozen_string_literal: true
# CHR_SET off: a program that sets a constant by name.
WS = " \t"
def ws(s) = WS.include?(s[0])
p ws("x"), ws(" ")
Object.const_set(:WS, "x")
p ws("x"), ws(" ")
