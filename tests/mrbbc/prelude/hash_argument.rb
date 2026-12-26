# frozen_string_literal: true

# A brace-less hash is a core method's last positional argument, also when the program defines the name itself
class Box
  def fetch(key, all: 0) = [key, all]
  def include?(**names) = names
end
r = %w[a b].each_with_object(all: 1) { |v, h| h[v] = v }
p r
x = %w[a b].each_with_object("ALL" => 1, k: 2) do |v, h|
  h[v] = v
end
p x
options = { q: 1 }
p [1, 2].each_with_object(**options) { |v, h| h[v] = v }, options
p [1, 2].inject(a: 1) { |h, v| h.merge(v => v) }
p [3].push(a: 1), [3].unshift(b: 2), [1].include?(a: 1), [{ a: 1 }].index(a: 1), [{ a: 1 }].include?(a: 1), [{ a: 1 }].count(a: 1)
p({ k: { a: 1 } }.fetch(:z, a: 1), { a: 1 }.each_with_object(z: 0) { |(k, v), h| h[k] = v })
p [1].insert(1, w: 1), (1..2).each_with_object(s: 0) { |v, h| h[:s] += v }
p({ 1 => { a: 1 } }.key(a: 1), [{ a: 1 }].delete(a: 1), { a: 1 }.value?(b: 1), [1].fetch(5, a: 2))
p Box.new.fetch(1, all: 3), Box.new.include?(a: 1)
