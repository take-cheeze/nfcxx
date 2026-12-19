class Array
  def zz_sorted = sort_by { |v| -v }
  def zz_idx = each_with_index { |v, i| v + i }
  def zz_max = max_by { |v| v % 5 }
  def zz_min = min_by { |v| v % 5 }
  def zz_part = partition { |v| v.odd? }
end
a = [3, 1, 4, 1, 5, 9, 2, 6]
[a.zz_sorted, a.zz_idx, a.zz_max, a.zz_min, a.zz_part]
