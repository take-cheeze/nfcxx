# Unary minus, Float#nan? and truncate, Comparable#between?, Kernel#Float of a String, Array#clear and Hash#clear,
# blockless each_char with all? of a block, and Array#all? with a block.
a = [1, 2]
h = { "k" => 1 }
a.clear
h.clear
x = 7
y = 2.5
out = [-x, -y, (0.0 / 0.0).nan?, 2.7.truncate, -2.7.truncate, 5.between?(1, 10), 11.between?(1, 10), Float("1.5"),
       Float(" -2.5e-3 "), a, h, "0129".each_char.all? { |c| c >= "0" && c <= "9" }, [1, nil].all? { |v| v }]
out
