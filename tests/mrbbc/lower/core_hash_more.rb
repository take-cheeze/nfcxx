# Hash: assoc, fetch_values, transform_keys with names, store, shift, replace, merge of several, <=, flatten, to_proc.
r = []
r << begin
  [{a: 1, b: 2}.assoc(:b), {a: 1}.assoc(:c), {a: 1, b: 2}.rassoc(2)]
end
r << begin
  [{a: 1, b: 2}.fetch_values(:a, :b), {a: 1}.fetch_values(:a, :c) { |k| k.to_s }, {a: 1}.fetch_values]
end
r << begin
  {a: 1}.fetch_values(:zz) rescue [$!.class, $!.message]
end
r << begin
  [{a: 1, b: 2}.transform_keys({a: :c}).to_a, {a: 1, b: 2}.transform_keys({a: :c}) { |k| k.to_s }.to_a]
end
r << begin
  h = {b: 2}; x = h.store(:a, 1); [x, h.to_a, h.default_proc, Hash.new { 1 }.default_proc.class, h.compare_by_identity?, {}.compare_by_identity.compare_by_identity?]
end
r << begin
  h = {a: 1, b: 2}; [h.shift, h.to_a, h.shift, h.shift, h.size]
end
r << begin
  h = {a: 1}; h.replace({b: 2, c: 3}); g = h.replace(h); [h.to_a, g.equal?(h)]
end
r << begin
  h = {a: 1}; h.replace(Hash.new(7)); [h[:q], h.size]
end
r << begin
  {a: 1}.replace(3) rescue [$!.class, $!.message]
end
r << begin
  [{a: 1}.merge.to_a, {a: 1}.merge({b: 2}, {a: 3}).to_a, {a: 1}.merge({a: 2}, {a: 3}) { |k, o, n| o + n }.to_a]
end
r << begin
  h = {a: 1}; h.merge!({b: 2}, {c: 3}); h.update; h.update({a: 5}, {a: 6}) { |k, o, n| o * n }; h.to_a
end
r << begin
  require "set"; s = Set[1]; s.merge([2], [3]); s.to_a
end
r << begin
  [{a: 1} <= {a: 1, b: 2}, {a: 1} < {a: 1}, {a: 1} <= {a: 1}, {a: 1, b: 2} > {a: 1}, {a: 1} >= {a: 2}, {a: 1, b: 2} >= {b: 2}]
end
r << begin
  {a: 1} < 3 rescue [$!.class, $!.message]
end
r << begin
  [{a: [1,[2]]}.flatten, {a: [1,[2]]}.flatten(2), {a: [1,[2]]}.flatten(0), {a: [1,[2]]}.flatten(-1)]
end
r << begin
  pr = {a: 1}.to_proc; [pr.call(:a), [:a, :b].map(&pr), pr.lambda?, [:a].map(&{a: 5})]
end
r << begin
  h = {a: 1}; e = h.each_pair; [e.class, e.next, e.to_a]
end
r
