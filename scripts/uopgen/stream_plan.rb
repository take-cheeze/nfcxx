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
      place_apart(items, align) { |(_, _, f, l), (_, _, first, last)| l < first || last < f }
    end

    # items: [[key, bytes, ..]]: any two of which the block says that they are never in use at the same time may share memory, however that is
    # known (steps in a row; vtcm_plan.rb: what waits for what)
    def place_apart(items, align = 1)
      done = []
      at = {}.compare_by_identity
      items.each do |item|
        key, bytes, = item
        at[key] = first_fit(done.filter_map { |lo, hi, other| [lo, hi] unless yield(item, other) }, bytes, align)
        done << [at[key], at[key] + bytes, item]
      end
      [at, done.map { |d| d[1] }.max || 0]
    end
  end

  # memory: bytes a core has for the buffers. queues: names of the copy queues; a queue has one copy under way at a time, and works while
  # the core computes. align: of a buffer. rate: bytes a queue brings in a cycle, roughly. banks: of a second memory that steps program
  # with what they compute with (weights), 0: none; free ones can be programmed while others compute.
  Machine = Struct.new(:memory, :queues, :align, :rate, :banks, keyword_init: true)

  # When every copy into the local memory starts, when every bank is programmed and where every buffer is, for steps that run one after
  # another.
  #
  # A step has `name`; `bufs`, the buffers it touches; `loads`, { queue => [source, buffer, bytes] }, what has to be there before it
  # runs; `takes`, the queues it copies with itself; `cycles`, about how long it computes; `banks`, how many it computes with (0: none),
  # which gets their first in `bank`; `fill`, about how many cycles programming them takes (nil: the step does that itself); and `chain`,
  # whether it can be queued behind the step before while that still runs. A buffer has `bytes`, and gets its place in `at`.
  #
  # Everything starts as early as it can: a copy when its queue is free, a step's banks when its copies are there and the step before
  # that uses banks runs, if it uses others. The estimates only decide what to wait for while a step runs. A buffer is live from where
  # its copy starts: where the memory is short, a copy that is there early starts later, and so on until everything fits.
  class StreamPlan
    Overflow = Class.new(StandardError)

    attr_reader :bytes, :cycles # of the memory in use; the estimate for the program

    def initialize(machine, steps)
      @machine = machine
      @steps = steps
      @queue = machine.queues.to_h { |q| [q, steps.each_index.select { |i| steps[i].loads.key?(q) }] }
      choose_banks
      fit
    end

    # The program: yields [:load, queue, step], [:wait, queue], [:fill, step], [:run, step] and [:finish, step]. What comes between a step's
    # :run and :finish happens while it computes; its :run comes before the :finish of the step before where it is queued behind that,
    # and has to start after it. A queue is waited for before it is used again, and before the step that needs what
    # it brings.
    def each(&) = @events.each(&)

    # The step load [queue, i] starts beside; i: at its own.
    def start(queue, i) = @start.fetch([queue, i])

    private

    # Neighbours sit at opposite ends, so they share no bank if there are enough for both.
    def choose_banks
      last = nil
      @steps.each { |s| s.bank = 0 }
      @users = @steps.each_index.select { |i| @steps[i].banks.positive? }
      @users.each do |i|
        s = @steps[i]
        s.bank = @machine.banks - s.banks if last&.bank&.zero? && s.fill
        last = s
      end
    end

    def apart?(a, b) = a.bank + a.banks <= b.bank || b.bank + b.banks <= a.bank

    def fit
      own = @queue.flat_map { |q, l| l.map { |i| [[q, i], i] } }.to_h
      schedule(own)
      worst, bytes = usage(lifetimes).each_with_index.max.reverse
      raise Overflow, "#{bytes} bytes at #{@steps[worst].name}" if bytes > @machine.memory
      # which copy gives way: the one needed last, or the biggest; and how many copies ahead a queue may be
      ranks = [->(q, i) { [i, @steps[i].loads[q][2]] }, ->(q, i) { [@steps[i].loads[q][2], i] }]
      floors = [1, 2, @steps.size].map { |n| @queue.flat_map { |q, l| l.each_with_index.map { |i, k| [[q, i], k < n ? 0 : l[k - n]] } }.to_h }
      plans = ranks.product(floors).filter_map do |rank, floor|
        squeeze(rank, floor) && [@cycles, @events, @start]
      end
      raise Overflow, "#{bytes} bytes live at #{@steps[worst].name}, in pieces that do not fit" if plans.empty?
      @cycles, @events, @start = plans.min_by(&:first)
      @bytes = place(lifetimes)
    end

    # Delays copies until everything fits: at every step with too much in memory, copies for later steps start after it instead. Where the
    # buffers fit by size but not in one piece, the same with less memory. False if that does not help.
    def squeeze(rank, floor)
      floor = floor.dup
      limit = @machine.memory
      loop do
        schedule(floor)
        live = lifetimes
        used = usage(live)
        if used.max <= @machine.memory
          return true if place(live) <= @machine.memory
          limit = [limit, used.max].min - (@machine.memory / 64.0).ceil
        end
        early = @start.select { |(_, i), from| from < i }
        return false if early.empty?
        used.each_index do |w|
          next if used[w] <= limit
          near = early.select { |(_, i), from| from <= w && w < i }.keys.sort_by { |q, i| rank.(q, i) }
          while used[w] > limit && (q, i = near.pop)
            (early.delete([q, i])..w).each { |k| used[k] -= @steps[i].loads[q][2] }
            floor[[q, i]] = w + 1
          end
        end
      end
    end

    # Sets @events, @start and @cycles; load [queue, i] does not start before step floor[[queue, i]].
    def schedule(floor)
      @events = []
      @start = {}
      left = @queue.transform_values(&:dup)
      coming = {} # queue -> [step, when it is there]
      filled = {} # step -> when
      now = 0
      wait = lambda do |q|
        _, there = coming.delete(q)
        next unless there
        @events << [:wait, q]
        now = [now, there].max
      end
      load = lambda do |q, beside|
        i = left[q].shift
        @events << [:load, q, @steps[i]]
        @start[[q, i]] = beside
        coming[q] = [i, now + @steps[i].loads[q][2] / @machine.rate]
      end
      ahead = ->(q, i) { load.(q, i) if !coming[q] && left[q][0] && floor[[q, left[q][0]]] <= i }
      fill = lambda do |i|
        @events << [:fill, @steps[i]]
        filled[i] = [now, *filled.values.last].max + @steps[i].fill
      end
      user = 0 # the next of @users
      @steps.each_with_index do |s, i|
        chain = i.positive? && s.chain && (s.banks.zero? || filled[i]) && s.takes.none? { |q| coming[q] } &&
                s.loads.each_key.none? { |q| left[q][0] == i || coming[q]&.first == i }
        s.loads.each_key do |q|
          if left[q][0] == i
            wait.(q)
            load.(q, i)
          end
          wait.(q) if coming[q] && coming[q][0] == i
        end
        fill.(i) if s.banks.positive? && s.fill && !filled[i]
        s.takes.each(&wait)
        @events.insert(-2, [:run, s]) if chain # its copies' buffers may be what the step before still uses
        (@machine.queues - s.takes).each { |q| ahead.(q, i) }
        @events << [:run, s] unless chain
        stop = [now, filled[i] || 0].max + s.cycles
        user += 1 if @users[user] == i
        loop do
          n = @users[user]
          if n && !filled[n] && @steps[n].fill && (s.banks.zero? || apart?(s, @steps[n])) &&
             @steps[n].loads.each_key.none? { |q| left[q].include?(n) || coming[q]&.first == n }
            fill.(n)
          end
          q, = coming.select { |_, (j, there)| j == i + 1 || there <= stop }.min_by { |_, (_, there)| there }
          break unless q
          wait.(q)
          ahead.(q, i)
        end
        @events << [:finish, s]
        now = [now, stop].max
      end
      @cycles = now
    end

    # { buffer => [first step, last step] }
    def lifetimes
      live = {}.compare_by_identity
      @steps.each_with_index { |s, i| s.bufs.each { |b| (live[b] ||= [i, i])[1] = i } }
      @start.each { |(q, i), from| (l = live[@steps[i].loads[q][1]])[0] = [l[0], from].min }
      live
    end

    # The live bytes at every step.
    def usage(live)
      change = Array.new(@steps.size + 1, 0)
      live.each do |b, (f, l)|
        change[f] += b.bytes
        change[l + 1] -= b.bytes
      end
      sum = 0
      change[..-2].map { |c| sum += c }
    end

    def place(live)
      order = live.sort_by { |b, (f, l)| [-b.bytes, f, l] }
      at, bytes = Arena.place(order.map { |b, (f, l)| [b, b.bytes, f, l] }, @machine.align)
      at.each { |b, where| b.at = where }
      bytes
    end
  end
end
