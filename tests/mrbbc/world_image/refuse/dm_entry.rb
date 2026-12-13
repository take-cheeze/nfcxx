# refused: not a method a def made
# A capture-free define_method with a literal block is lowered as a static method, so the image takes it; a block that comes
# from a variable is not a def's, and it stays refused.
class G
  blk = proc { |x| puts(x) }
  define_method(:run, &blk)
end
G.new.run(1)
