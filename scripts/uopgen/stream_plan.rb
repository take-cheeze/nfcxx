# frozen_string_literal: true
# Planning for a chip whose cores compute out of a small local memory that explicit copies fill (docs/notes/uop-stream-plan.md). Nothing
# here knows a chip: a target describes its machine and its steps, and turns the events of StreamPlan#each into its own commands.
module UopGen
  module Arena
    module_function

    # The lowest place for `size` bytes between `busy` ones, [[from, to]] in any order.
    def first_fit(busy, size, align = 1)
      at = 0
      busy.sort.each do |lo, hi|
        break if at + size <= lo
        at = [at, (hi + align - 1) / align * align].max
      end
      at
    end

    # items: [[key, bytes, first, last]] in the order they are placed, each live from `first` to `last`. Returns [{ key => place }, bytes].
    # Keys are compared by identity.
    def place(items, align = 1)
      done = []
      at = {}.compare_by_identity
      items.each do |key, bytes, first, last|
        at[key] = first_fit(done.filter_map { |lo, hi, f, l| [lo, hi] if f <= last && l >= first }, bytes, align)
        done << [at[key], at[key] + bytes, first, last]
      end
      [at, done.map { |d| d[1] }.max || 0]
    end
  end

  # memory: bytes a core has for the buffers. queues: names of the copy queues; a queue has one copy under way at a time, and works while
  # the core computes. align: of a buffer.
  Machine = Struct.new(:memory, :queues, :align, keyword_init: true)

  # When every copy into the local memory starts and where every buffer is, for steps that run one after another.
  #
  # A step has `name`; `bufs`, the buffers it touches; `loads`, { queue => [source, buffer, bytes] }, what has to be there before it
  # runs; and `takes`, the queues it copies with itself. A buffer has `bytes`, and gets its place in `at`. A copy starts beside the last
  # step that waited for its queue, so it hides behind that step's work. Its buffer is live from there on: where the memory is short, the
  # biggest such copy at the worst step starts at its own step instead, and so on until everything fits.
  class StreamPlan
    Overflow = Class.new(StandardError)

    attr_reader :bytes # of the memory in use

    def initialize(machine, steps)
      @machine = machine
      @steps = steps
      @bytes = fit
    end

    # The program: yields [:load, queue, step], [:wait, queue] and [:run, step]. A queue is waited for before it is used again, and before
    # the step that needs what it brings.
    def each
      busy = {}
      begun = {}
      wait = ->(q) { yield :wait, q if busy.delete(q) }
      load = lambda do |q, i|
        wait.(q)
        yield :load, q, @steps[i]
        busy[q] = begun[[q, i]] = true
      end
      ahead = Hash.new { |h, k| h[k] = [] } # step -> the loads that start beside it
      @start.each { |q, m| m.each { |i, from| ahead[from] << [q, i] if from < i } }
      @steps.each_with_index do |s, i|
        s.loads.each_key do |q|
          load.(q, i) unless begun[[q, i]]
          wait.(q)
        end
        ahead[i].each { |q, j| load.(q, j) }
        s.takes.each(&wait)
        yield :run, s
      end
    end

    # The step load [queue, i] starts beside; i: at its own.
    def start(queue, i) = @start.fetch(queue).fetch(i)

    private

    def fit
      @late = @steps.each_index.flat_map { |i| @steps[i].loads.keys.map { |q| [[q, i], true] } }.to_h
      worst, bytes = peak(lifetimes)
      raise Overflow, "#{bytes} bytes at #{@steps[worst].name}" if bytes > @machine.memory
      @late = {}
      loop do
        live = lifetimes
        worst, bytes = peak(live)
        top = bytes > @machine.memory ? bytes : place(live)
        return top if top <= @machine.memory
        early = @start.flat_map { |q, m| m.filter_map { |i, from| [q, i] if from < i } }
        near = early.select { |q, i| worst.between?(@start[q][i], i) }
        near = early if near.empty?
        raise Overflow, "#{top} bytes, #{bytes} of them live at #{@steps[worst].name}" if near.empty?
        @late[near.max_by { |q, i| @steps[i].loads[q][2] }] = true
      end
    end

    def starts(queue)
      loads = @steps.each_index.select { |i| @steps[i].loads.key?(queue) }
      loads.each_with_index.to_h { |i, k| [i, k.zero? || @late[[queue, i]] ? i : loads[k - 1]] }
    end

    # { buffer => [first step, last step] }
    def lifetimes
      live = {}.compare_by_identity
      @steps.each_with_index { |s, i| s.bufs.each { |b| (live[b] ||= [i, i])[1] = i } }
      @start = @machine.queues.to_h { |q| [q, starts(q)] }
      @start.each { |q, m| m.each { |i, from| (l = live[@steps[i].loads[q][1]])[0] = [l[0], from].min } }
      live
    end

    # The step with the most live bytes, and those.
    def peak(live)
      change = Array.new(@steps.size + 1, 0)
      live.each do |b, (f, l)|
        change[f] += b.bytes
        change[l + 1] -= b.bytes
      end
      sum = 0
      change.each_with_index.map { |c, i| [i, sum += c] }.max_by(&:last)
    end

    def place(live)
      order = live.sort_by { |b, (f, l)| [-b.bytes, f, l] }
      at, bytes = Arena.place(order.map { |b, (f, l)| [b, b.bytes, f, l] }, @machine.align)
      at.each { |b, where| b.at = where }
      bytes
    end
  end
end
