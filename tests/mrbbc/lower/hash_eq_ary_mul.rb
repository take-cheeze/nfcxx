# Hash#== (same pairs, == values) and Array#* with an Integer
a = { 'x' => 1, :y => [2, 3] }
b = { :y => [2, 3], 'x' => 1 }
r = []
r << (a == b)
r << ({ 'x' => 1 } == { 'x' => 2 })
r << ({ 'x' => 1 } == { 'x' => 1, 'z' => 2 })
r << ({} == {})
r << ([1, 2] * 3)
r << ([] * 4)
r << ([7] * 0)
r
