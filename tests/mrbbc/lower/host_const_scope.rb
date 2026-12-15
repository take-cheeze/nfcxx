# A program's File (Foo::File, Mx::File) is the File only where Ruby's lookup reaches it (const_may_be_program): File.join
# at the top level, in an unrelated class and as ::File is the core's; in Foo, and in a class that includes Mx, it is the
# program's, which has no join (the NoMethodError's class: its message is mruby's wording). CRuby's run (the pinned
# mruby has no File).
module Foo
  class File
    def self.tag
      "Foo::File"
    end
  end

  def self.join_here
    File.join("a", "b")
  rescue NoMethodError => e
    e.class
  end

  def self.top_join
    ::File.join("c", "d")
  end
end

module Mx
  class File
  end
end

class Inc
  include Mx

  def join_here
    File.join("e", "f")
  rescue NoMethodError => e
    e.class
  end
end

class Bar
  def join_here
    File.join("g", "h")
  end
end

[File.join("x", "y"), Bar.new.join_here, Foo.join_here, Foo.top_join, Inc.new.join_here, Foo::File.tag]
