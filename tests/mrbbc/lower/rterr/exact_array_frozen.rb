# push through an alias of an ARRAY literal that was frozen: the arm still raises FrozenError (mrbbc_ary_push checks frozen).
a = [1, 2]
b = a
b.freeze
a.push(3)
