# File.join where the program defines a File of its own in another module: the site's File is the host's, and in the
# module File is the program's
module Lib
  class File
    def self.join(*parts)
      parts.join("+")
    end
  end

  def self.inner(a, b)
    File.join(a, b)
  end
end
module App
  def self.path(a, b)
    File.join(a, b)
  end
end
[App.path("a", "b"), Lib.inner("a", "b")]
