module MConst
  A = 1
  B = 2
  def self.own
    constants(false)
  end
end

class CConst < MConst.class == Module ? Object : Object
  include MConst
  X = 10
end

a = []
a.push(line: 1, ok: true)
a.append(2, k: 3)
kw = { z: 9 }
a.push(**kw)
[a, MConst.own, MConst.constants(false), CConst.constants(false)]
