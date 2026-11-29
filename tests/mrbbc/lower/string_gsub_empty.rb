# An empty match is replaced, and then the character after it is copied: the matches of // are at every character boundary.
["abc".gsub(//, "-"), "aaa".gsub(/a*/, "-"), "x".gsub(/y*/, "-"), "éa".gsub(//, "-"), "ab".gsub(/x*/, "-")]
