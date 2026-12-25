# frozen_string_literal: true
# Straight-line DPU programs over virtual registers: an operation list in source order -> scheduled instructions with
# registers. The DPU works on 64 lanes of float18 (10-bit mantissa); it waits for an operand that is not there yet, so any
# order that keeps dependences and the streams' order is right, and the order only decides how much it waits.
#
#   a = DpuAsm.new(constants)
#   v = a.mul(:in0_f16, :in1_f32); a.push(:out_f16, v, last: true); a.finish => [instructions]
#
# Streams: reading one takes its next vector, writing one appends to it. The last write of a loop's iteration is marked.
class DpuAsm
  # stream operands: port + element type (0 the IMC's int32 sums, 1 fp16, 2 fp32; an output's 0 is int8); 16: IFD 1
  IN = { mvm: 0, in0_f16: 1, in0_f32: 2, in1_f16: 17, in1_f32: 18 }.freeze
  OUT = { out_i8: 0, out_f16: 1, out_f32: 2 }.freeze
  LAST = 16
  # Two register files: 8 registers an instruction reads any number of, and 64 with one read port: an instruction that reads
  # two different ones of them gets a wrong value, without an error (a lookup, whose table is one, returns 0). There is
  # nothing at 40..63.
  LOW = (32..39).freeze
  HIGH = (64..127).freeze
  # operation -> [opcode, operands]
  OPS = { mov: [0, 1], fma: [2, 3], madd: [3, 2], mul: [4, 2], add: [5, 2], sub: [6, 2], max: [8, 2], min: [9, 2], max_reduce: [10, 1],
          add_reduce: [12, 1], lut: [14, 2] }.freeze
  FORMATS = { 1 => :one_input_op, 2 => :two_input_op, 3 => :three_input_op }.freeze
  LATENCY = 5 # issues between an operation and one that uses it without waiting
  WINDOWS = [8, 4, 2, 1].freeze # how far down the source order an operation may be taken from: the first that fits

  Op = Struct.new(:name, :dst, :srcs)

  # fixed: { name => register } values that live through the whole program (loaded by the command's init instructions)
  def initialize(fixed = {})
    @fixed = fixed
    @ops = []
    @n = 0
  end

  OPS.each_key { |name| define_method(name) { |*srcs, to: nil| emit(name, to || (@n += 1), srcs) } }

  def push(stream, v, last: false) = emit(:mov, OUT.fetch(stream) + (last ? LAST : 0), [v], out: true)

  # An operation whose result goes straight to the output.
  def push_op(name, stream, *srcs, last: false) = emit(name, OUT.fetch(stream) + (last ? LAST : 0), srcs, out: true)

  # A coefficient pair's register (`madd`'s second operand: x -> x pair[0] + pair[1]); a register file of its own.
  Pair = Struct.new(:reg)

  def finish
    low = low_values
    WINDOWS.each { |w| program = schedule(low, w) and return program }
    raise "DPU registers exhausted"
  end

  # Whether an instruction keeps to the one read port of HIGH (a coefficient pair is in a file of its own).
  def self.readable?(i)
    regs = i.values_at(:src0, :src1, :src2)
    regs[1] = nil if i[:format] == :two_input_op && i[:opcode] == OPS[:madd][0]
    regs.compact.uniq.count { |r| HIGH.cover?(r) } <= 1
  end

  private

  def emit(name, dst, srcs, out: false)
    raise ArgumentError, "#{name}: #{srcs.size} operands" unless srcs.size == OPS.fetch(name)[1]
    @ops << Op.new(name, out ? [:out, dst] : dst, srcs)
    dst
  end

  # The values that have to be in LOW: of two an operation reads, one. Rather one that settles many such operations (a factor
  # of 40 others) and lives briefly.
  def low_values
    first, last = {}, {}
    @ops.each_with_index do |o, i|
      first[o.dst] = i unless o.dst.is_a?(Array)
      o.srcs.each { |s| last[s] = i if s.is_a?(Integer) }
    end
    high = ->(s) { s.is_a?(Integer) || (s.is_a?(Symbol) && @fixed.key?(s) && HIGH.cover?(@fixed[s])) }
    clashes = @ops.map { |o| o.srcs.select(&high).uniq }.select { |v| v.size > 1 }
    count = clashes.flatten.tally
    low = {}
    clashes.each do |v|
      left = v.reject { |s| low[s] }
      while left.size > 1
        pick = left.select { |s| s.is_a?(Integer) }.min_by { |s| (last[s] - first[s]).fdiv(count[s]) }
        raise ArgumentError, "two constants of the wide register file in one operation" unless pick
        low[left.delete(pick)] = true
      end
    end
    low
  end

  # Greedy: of the next operations in source order, the first whose operands are ready and whose result has a register; none:
  # the one ready soonest. Every port's reads and the output's writes keep their order. A freed register goes to the end of its
  # file's queue. nil: no register for any operation that could be next.
  def schedule(low, window)
    left = @ops.dup
    uses = @ops.flat_map { |o| o.srcs.grep(Integer).uniq }.tally
    free = { true => LOW.to_a - @fixed.values, false => HIGH.to_a - @fixed.values }
    ready = Hash.new(0) # value -> the issue slot it can be used at
    reg = {}
    out = []
    until left.empty?
      blocked = {}
      best = nil
      left.first(window).each_with_index do |o, at|
        ports = o.srcs.select { |s| IN.key?(s) }.map { |s| IN[s] >= 16 ? :in1 : s == :mvm ? :mvm : :in0 }
        ports << :out if o.dst.is_a?(Array)
        values = o.srcs.grep(Integer).uniq
        stuck = ports.any? { |p| blocked[p] } || values.any? { |v| !reg.key?(v) }
        unless stuck || o.dst.is_a?(Array)
          stuck = free[low.key?(o.dst)].empty? && values.none? { |v| uses[v] == 1 && low.key?(v) == low.key?(o.dst) }
        end
        unless stuck
          wait = [values.map { |v| ready[v] }.max.to_i - out.size, 0].max
          best = [wait, at] if best.nil? || wait < best[0]
          break if wait.zero?
        end
        ports.each { |p| blocked[p] = true }
      end
      return unless best
      out << issue(left.delete_at(best[1]), low, uses, free, reg)
      ready[@issued] = out.size - 1 + LATENCY
    end
    out
  end

  def issue(o, low, uses, free, reg)
    srcs = o.srcs.map do |s|
      case s
      when Pair then s.reg
      when Integer then reg.fetch(s)
      else IN[s] || @fixed.fetch(s)
      end
    end
    o.srcs.grep(Integer).uniq.each { |v| free[low.key?(v)] << reg[v] if (uses[v] -= 1).zero? }
    @issued = o.dst
    dst = o.dst.is_a?(Array) ? o.dst[1] : reg[o.dst] = free[low.key?(o.dst)].shift
    free[low.key?(o.dst)] << dst unless o.dst.is_a?(Array) || uses.key?(o.dst) # never read
    code, n = OPS[o.name]
    i = { format: FORMATS[n], opcode: code, dst: }.merge(%i[src0 src1 src2].zip(srcs).first(n).to_h)
    raise "two registers of the wide file: #{i}" unless self.class.readable?(i)
    i
  end
end
