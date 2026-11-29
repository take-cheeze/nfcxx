class Foo
  def v
    1
  end
end
keep = Foo.new
i = 0
while i < 300
  o = Foo.new
  def o.v
    2
  end
  keep = o if i == 250
  i += 1
end
fresh = Foo.new
keep.v * 10 + fresh.v
