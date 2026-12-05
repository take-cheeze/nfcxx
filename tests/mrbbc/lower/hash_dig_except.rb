# dig through Hashes and Arrays (a Hash's default too), Hash#except and Hash#slice, values_at, has_key? and member?
h = {a: {b: [10, {c: "deep"}]}, d: 3, "s" => nil}
dflt = Hash.new { |hash, k| hash[k] = k.to_s * 2 }
nested = {x: dflt}
r = [h.dig(:a, :b, 1, :c), h.dig(:a, :b, 0), h.dig(:a, :zz, 3), h.dig("s", 1), [[1, [2, 3]]].dig(0, 1, -1),
     [[1]].dig(5, 0), nested.dig(:x, :y), dflt, [{k: 1}].dig(0, :k)]
r += [h.except(:d), h.except, h.except(:a, "s", :nope), h.slice(:d, :a, :zz), h.slice("s"), h.slice]
r += [h.values_at(:d, :x, "s"), [1, 2, 3].values_at(0, 2, 5, -1), [].values_at, dflt.values_at(:q)]
r += [h.has_key?(:d), h.has_key?(:e), h.member?("s"), h.member?("t")]
r
