# Hash#default_proc=: a lambda or proc that a missing key calls with the hash and the key (replacing a default value), its
# result returned and not stored unless the proc stores it, and nil to remove it again
def all
  pass = ->(_h, key) { "pass #{key}" }
  h = { a: 1 }
  r = (h.default_proc = pass)
  out = [r.equal?(pass), h[:a], h[:b], h.size]
  memo = {}
  memo.default_proc = ->(hash, key) { hash[key] = key * 2 }
  out << memo[3] << memo.keys
  d = Hash.new(0)
  d.default_proc = pass
  out << d[:z]
  d.default_proc = nil
  out << d[:z].inspect
  idx = [[:x, 1], [:y, 2]].to_h.tap { |t| t.default_proc = pass }
  out << idx[:x] << idx[:q]
  out
end

all
