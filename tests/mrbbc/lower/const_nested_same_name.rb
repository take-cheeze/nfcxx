# A class nested in a module with the name of a top-level class (LCF::File, File): a top-level class's body and methods
# that name it read the top-level one, the module's code reads its own, and a qualified name reads the nested one. A
# module Object includes (Gfx) makes its classes top-level names too (Paint), unless a top-level class has the name.
module LCF
  class File
    def self.kind; :lcf_file; end
    def self.inner; File; end
  end
end
class Game
  def self.outer; File; end
end
module Gfx
  class Paint
    def self.kind; :paint; end
  end
end
class Object
  include Gfx
end
class Game
  def self.paint; Paint.kind; end
end
[Game.paint, Paint.equal?(Gfx::Paint), Game.outer.equal?(::File), Game.outer.to_s, LCF::File.kind, LCF::File.inner.equal?(LCF::File), LCF::File.to_s]
