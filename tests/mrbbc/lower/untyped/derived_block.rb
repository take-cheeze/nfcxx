# shims: 0
# derived "&" is refused (a block): the native takes a block, so the send dispatches and the block reaches the native
class Calc
end
Calc.new.each_blk { 2 }
