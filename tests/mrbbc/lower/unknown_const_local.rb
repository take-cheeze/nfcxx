# A local assigned only values of a constant the program never defines (Zlib::Inflate, as optcarrot's zip_extract): its
# sends are run-time refusals, so the method compiles, and a path that never runs it works. So does a send with keyword
# arguments on such a constant (StackProf.start).
class Rom
  def self.inflate(data)
    zs = Zlib::Inflate.new(-15)
    data = zs.inflate(data)
    zs.finish
    zs.close
    data
  end

  def self.load(name)
    name.end_with?(".zip") ? inflate(name) : name.upcase
  end
end
def profile
  StackProf.start(mode: :cpu, out: "x", raw: true)
end
[Rom.load("lan.nes"), 1]
