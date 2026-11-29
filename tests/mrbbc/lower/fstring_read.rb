# frozen_string_literal: true
# A frozen string literal (FSTRING): reading it, concatenating it, and comparing it.
a = "ab"
b = a + "cd"
[a, b, a.length, a == "ab", b.length]
