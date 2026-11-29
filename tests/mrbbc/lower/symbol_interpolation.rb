n = 3
word = "hello"
a = :"name_#{n}"
b = %I[#{word} fixed x#{n}]
[a, b, a == :name_3, a.to_s, :"#{word}", :"", :"with space"]
