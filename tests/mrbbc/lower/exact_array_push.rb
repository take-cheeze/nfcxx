# EXACT_CORE_ARMS: push and << on an ARRAY literal (exactly Array) take the builtin with no class test; an alias of it too.
a = [1]
a.push(2, 3)
a << 4
b = a
b.push(5)
a.push(6) << 7
