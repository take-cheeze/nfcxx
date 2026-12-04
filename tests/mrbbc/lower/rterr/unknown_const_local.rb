# the constant's NameError comes first when the method runs
def inflate(data)
  zs = Zlib::Inflate.new(-15)
  zs.inflate(data)
end
inflate("x")
