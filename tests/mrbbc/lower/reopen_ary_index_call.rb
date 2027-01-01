# A reopened Array#[]: an Integer index reads the builtin (the VM's GETIDX, the lowered code's read in place); a Float, a Range
# or a String index is a call of the program's method.
class Array
  def [](i)
    at(i).to_i + 1
  end
end
def t5(src)
  s = 0.0
  i = 0.0
  while i < 3.0
    s += src[i]
    i += 1.0
  end
  s
end
a = [1, 2, 3, 4]
p t5(a)
p a[1]
p a[-1]
p a[9]
begin
  p a[1..2]
rescue TypeError
  p :type_error
end
r = 0...2
begin
  p a[r]
rescue TypeError
  p :type_error
end
begin
  p a["x"]
rescue TypeError
  p :type_error2
end
p a[1.5]
p [[1, 2], [3]].map { |x| x[0] }
