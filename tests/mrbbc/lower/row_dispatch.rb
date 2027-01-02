# ROW_DISPATCH: a splat send of a constant table's row is a guarded direct call. The first loop takes the predicted rows; the
# rest break what the prediction assumed, and every line must be as mruby prints it.
class CPU
  MODES = [:imm, :zpg, nil, :abs]
  TABLE = []

  def self.op(codes, args)
    codes.each do |code|
      if args.is_a?(Array) && [:r_op, :w_op].include?(args[0])
        kind, instr, mode = args
        mode = MODES[code >> 2 & 3]
        row = [kind, instr, mode]
        row << (mode.to_s.start_with?("z") ? :store_zpg : :store_mem) if kind == :w_op
        TABLE[code] = row
      else
        TABLE[code] = [*args]
      end
    end
  end

  op([0, 1, 3], [:r_op, :lda, :x])
  op([4, 5, 7], [:w_op, :sta, :x])
  op([12], :tax)
  op([13], [:nop, 1, 2])
  op([14, 15], :hidden)

  attr_reader :log

  def initialize
    @log = []
    @op = 0
  end

  def imm(r, w)
    @log << [:imm, r, w]
  end
  def zpg(r, w)
    @log << [:zpg, r, w]
  end
  def abs(r, w)
    @log << [:abs, r, w]
  end
  def lda
    @log << :lda
  end
  def sta
    @log << :sta
  end
  def tax
    @log << :tax
  end
  def nop(a, b)
    @log << (a + b)
  end
  def store_zpg
    @log << :store_zpg
  end
  def store_mem
    @log << :store_mem
  end

  def r_op(instr, mode)
    send(mode, true, false)
    send(instr)
  end

  def w_op(instr, mode, store)
    send(mode, false, true)
    send(instr)
    send(store)
  end

  def run(i)
    @op = i
    send(*TABLE[@op])
    @log.size
  end

  def try(i)
    run(i)
  rescue StandardError => e
    e.instance_of?(NoMethodError) ? e.class.to_s : "#{e.class}: #{e.message}"
  end

  private

  def hidden
    @log << :hidden
  end
end

class Sub < CPU
  def lda
    @log << :sub_lda
  end
  def imm(r, w)
    @log << [:sub_imm, r, w]
  end
end

c = CPU.new
[0, 1, 3, 4, 5, 7, 12, 13, 14, 15].each { |i| p [i, c.try(i)] }
p c.log
s = Sub.new
[0, 4, 12, 14].each { |i| p [i, s.try(i)] }
p s.log
# out of range, a hole, a negative index, not an Integer
p c.try(2), c.try(6), c.try(99), c.try(-1), c.try(-100), c.try(1.5), c.try(:x), c.try(nil)
# rows changed after the class body: an element replaced, pushed, popped, the row replaced
CPU::TABLE[0][1] = :sta
CPU::TABLE[1] << :extra
CPU::TABLE[3].pop
CPU::TABLE[4] = [:tax]
CPU::TABLE[5] = :tax
CPU::TABLE[7] = [:nop, 40, 2]
CPU::TABLE[12] = nil
CPU::TABLE[13] = [:nowhere]
CPU::TABLE[14] = []
CPU::TABLE[15] = [:nop, "a", "b"]
[0, 1, 3, 4, 5, 7, 12, 13, 14, 15].each { |i| p [i, c.try(i)] }
p c.log
# a method defined again at run time, and a singleton method
def c.tax
  @log << :singleton_tax
end
CPU::TABLE[12] = [:tax]
p c.try(12), c.log.last
class CPU
  def tax
    @log << :reopened_tax
  end
end
p s.try(12), s.log.last
# the callee raises, and the backtrace keeps its frames
class CPU
  def lda
    raise(ArgumentError, "bad lda")
  end
end
CPU::TABLE[1] = [:r_op, :lda, :zpg]
begin
  c.run(1)
rescue => e
  p e.message
end
0
