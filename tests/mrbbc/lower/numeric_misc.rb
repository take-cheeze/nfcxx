# Integer#to_s(base), divmod, times, Float#floor, finite?/nan?/infinite?, Array#sort_by, concat, format, Hash keys that are Arrays
def fmt_hex(c)
  format('\\x%02x', c) + format('%04X', c) + format('%d', -c)
end
h = { [1, 2] => :a, [1.0, 2] => :b, ['x', [3]] => :c }
r = []
r << 255.to_s(16) << -10.to_s(2) << 35.to_s(36)
r << 17.divmod(5) << -17.divmod(5)
n = 0
4.times { |i| n += i }
r << n
r << 2.7.floor << -2.5.floor
r << (1.0 / 0).infinite? << 0.0.nan? << 3.0.finite?
r << [3, 1, 2].sort_by { |x| -x }
a = [1]
a.concat([2, 3])
r << a
s = 'ab'
s.concat('cd')
r << s
r << fmt_hex(10)
r << h[[1, 2]] << h[[1.0, 2]] << h[['x', [3]]] << h.key?([9])
r
