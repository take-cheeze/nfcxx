# `class X` reopens the class the constant X names, also when that class has another name: an engine's class set as a
# top-level constant (`Bitmap = RGSS::Bitmap`) and reopened by the program, which aliases one of its methods.
module Engine
  class Canvas
    def blt = 1
  end
  module Tools
    def self.kind = 5
  end
end
Canvas = Engine::Canvas
Tools = Engine::Tools
class Canvas
  alias _blt blt
  def blt = _blt + 10
end
module Tools
  def self.more = kind + 100
end
[Canvas.equal?(Engine::Canvas), Engine::Canvas.new.blt, Engine::Tools.more]
