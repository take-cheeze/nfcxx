# frozen_string_literal: true
# Addresses in VTCM for a statically scheduled call: which buffers can be in use at the same time follows from the schedule's own
# dependencies, and buffers that cannot may share memory.
#
# A schedule is three tables in program order (hexagon_convnext.rb runs them): tasks (vector work, on any thread), jobs (matrix
# work, one after another) and loads (DMA). An entry waits for a range of earlier tasks (lo...hi), for the first `jobs` jobs and
# for the first `loads` loads; a job also for every job before it. A load waits for its `jobs` only: it may start any time after
# them, also beside the loads before it.
module UopGen
  module VTCMPlan
    class Error < StandardError; end

    # a place in a buffer, until the buffers have addresses
    Ref = Struct.new(:buf, :off) do
      def +(other) = Ref.new(buf, off + other)
    end

    # Which entries of a schedule have surely ended when another starts. Entries are bits of an integer: task(i), job(i), load(i)
    class Order
      def initialize(tasks, jobs, loads)
        @nt, @nj = tasks.size, jobs.size
        @before = Array.new(@nt + @nj + loads.size)
        jobs_done, loads_done = [0], [0] # [n]: the first n of them and all they waited for
        ended = ->(e) { @before[e] | 1 << e }
        after = ->(x) { (x.lo...x.hi).reduce(loads_done[x.loads]) { |m, k| m | ended.call(k) } }
        t = j = l = 0
        loop do
          at = [t, j, l]
          while l < loads.size && loads[l].jobs <= j
            @before[load(l)] = jobs_done[loads[l].jobs]
            loads_done << (loads_done[l] | ended.call(load(l)))
            l += 1
          end
          while t < @nt && tasks[t].hi <= t && tasks[t].jobs <= j && tasks[t].loads <= l
            @before[t] = after.call(tasks[t]) | jobs_done[tasks[t].jobs]
            t += 1
          end
          while j < @nj && jobs[j].hi <= t && jobs[j].loads <= l
            @before[job(j)] = after.call(jobs[j]) | jobs_done[j]
            jobs_done << (jobs_done[j] | ended.call(job(j)))
            j += 1
          end
          break if [t, j, l] == at
        end
        return if [t, j, l] == [@nt, @nj, loads.size]

        raise Error, "the schedule stops at task #{t} of #{@nt}, job #{j} of #{@nj}, load #{l} of #{loads.size}"
      end

      def task(i) = i
      def job(i) = @nt + i
      def load(i) = @nt + @nj + i
      def before?(a, b) = @before[b][a] == 1

      # [the entries as a mask, what has ended before the first of them can start]
      def span(entries) = [entries.reduce(0) { |m, e| m | 1 << e }, entries.map { |e| @before[e] }.reduce(:&)]
    end

    # sizes: {buffer => bytes}, uses: {buffer => entries that read or write it}. {buffer => address below limit}, or nil when this
    # finds no room. Larger buffers first, each at the lowest address where nothing it can meet lies.
    def self.place(sizes, uses, order, limit, align: 2048)
      span = sizes.to_h { |b, _| [b, order.span(uses.fetch(b))] }
      apart = ->((m, first), (n, other)) { m & other == m || n & first == n }
      placed = []
      sizes.sort_by.with_index { |(_, n), i| [-n, i] }.each do |b, n|
        at = 0
        placed.select { |(c, _, _)| !apart.call(span[b], span[c]) }.sort_by { |(_, a, _)| a }.each do |(_, a, e)|
          break if at + n <= a

          at = [at, (e + align - 1) / align * align].max
        end
        return nil if at + n > limit

        placed << [b, at, at + n]
      end
      placed.to_h { |(b, a, _)| [b, a] }
    end
  end
end
