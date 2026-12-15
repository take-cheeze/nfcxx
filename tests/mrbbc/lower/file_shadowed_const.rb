# A program constant File in another scope (a library's Lib::File) leaves File's class methods to the File the top level
# reads. CRuby 4.0's values (the pinned mruby has no File).
module Lib
  class File
    def self.open_count
      0
    end
  end

  def self.base
    File.open_count
  end
end
module App
  def self.save_dir(path)
    [File.dirname(path), File.join(path, "x.sav"), File.basename(path, ".rb")]
  end
end
[Lib.base, App.save_dir("proj/Save/a.rb"), File.join("a", "b")]
