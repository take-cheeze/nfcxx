# The full name of a nested class or module (the lowering passes its guess, mrbbc_class_in): kept where the outer's name
# makes it, built where it does not (a class under a cbase, or under an outer reached by another constant).
module Other
end
module Shell
  class Core
    module Part
    end
  end
  class Other::Leaf
  end
  Alias = Other
  class Alias::Leaf2
  end
end
[Shell::Core.to_s, Shell::Core::Part.to_s, Other::Leaf.to_s, Other::Leaf2.to_s, Shell::Core::Part.inspect]
