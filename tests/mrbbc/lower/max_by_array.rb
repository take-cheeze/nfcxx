# Array keys compare with <=> (key_order); mruby has no Array#>
[[[1, 2], [1, 1]].max_by { |x| x }, [3, 1, 2].min_by { |x| [x % 2, x] }]
