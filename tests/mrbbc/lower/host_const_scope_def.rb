# A program's Foo::File with its own join (so join is a program method): in Foo, File.join is Foo::File's; at the top level
# and in another class it is the core's. CRuby's run (the pinned mruby has no File).
module Foo
  class File
    def self.join(*parts)
      "foo:" + parts.join("+")
    end
  end

  def self.join_here
    File.join("a", "b")
  end
end

class Bar
  def join_here
    File.join("g", "h")
  end
end

[File.join("x", "y"), Bar.new.join_here, Foo.join_here]
