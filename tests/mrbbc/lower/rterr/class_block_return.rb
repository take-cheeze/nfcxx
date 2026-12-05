# A return in a block of a class body raises CRuby's LocalJumpError (the pinned mruby ends the class body instead: CRuby's
# error, class_block_return.want).
class A
  [1, 2].each { |x| return x }
end
:unreached
