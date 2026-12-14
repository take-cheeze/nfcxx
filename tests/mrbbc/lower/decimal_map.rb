def map_path(id)
  num = id.to_s
  num = "0#{num}" while num.size < 4
  "Map#{num}.lmu"
end

[map_path(1), map_path(12345), 0.to_s, (-9223372036854775807 - 1).to_s, 9223372036854775807.inspect]
