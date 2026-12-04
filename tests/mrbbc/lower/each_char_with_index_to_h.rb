# A blockless each_char whose Enumerator with_index (or each_with_index) and then to_h consume: the Hash of each character
# and its index, as Discourse's Base62::KEYS_HASH is built. A repeated character keeps its last index.
KEYS = "0123456789abcdef"
KEYS_HASH = KEYS.each_char.with_index.to_h
def pairs(s)
  s.each_char.each_with_index.to_h
end
[KEYS_HASH["f"], KEYS_HASH.size, pairs("abca"), pairs(""), "xyz".each_char.with_index.to_h]
