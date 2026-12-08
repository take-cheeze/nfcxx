h = { a: [1] }
h.default = [].freeze
m = /([a-z]+)-(\d+)?/.match("日本語abc-42xyz")
m2 = /([a-z]+)(-\d+)?/.match("日本語abcxyz")
[h[:a], h[:b], h[:b].frozen?, m.begin(0), m.end(0), m.offset(0), m.begin(1), m.end(1), m.begin(2), m.offset(2), m2.begin(2), m2.offset(2)]
