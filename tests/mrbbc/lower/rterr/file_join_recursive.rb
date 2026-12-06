# File.join of an Array that holds itself: CRuby's ArgumentError
a = ["x"]
a << a
File.join("top", a)
