inner = [1]
outer = [inner].freeze
inner << 2
key = "name"
h = { key => inner }.freeze
key << "x"
[outer, inner.frozen?, h.frozen?, key, h["name"]]
