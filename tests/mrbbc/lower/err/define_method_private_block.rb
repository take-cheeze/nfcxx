# define_method in a block of a class body that runs a bare private on one path only: the default visibility the block's
# method takes (CRuby's: the body's) is not known to the lowering
class Hidden
  private if ENV_FLAG = true
  %i[a b].each { |n| define_method(n) { n } }
end
Hidden.new
