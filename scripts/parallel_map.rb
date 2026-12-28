# frozen_string_literal: true

# A map over forked processes, for CRuby and for mrbbc's closed programs. The items are dealt out as the processes ask for
# them, first come first served (put the costliest first), and each process sends its results back with Marshal, so they are
# plain data. What the block changes in memory stays in the process that ran it.
#
# A process that cannot be had, ends early or cannot send its results costs only time: its items are left for the caller,
# and ParallelMap.map runs them in this process, where an error of the block is raised as itself. So a block may run twice
# for an item, and what it does outside memory has to bear that.
module ParallelMap
  MOST_NUMBERS = 4096 # (the numbers of the queue are all in its pipe before anything reads them: 16 KiB fit every system's)

  # The block's results for items, in their order
  def self.map(items, jobs, here: true, gc: true, &work)
    done, missing = run(items, jobs, here: here, gc: gc, &work)
    missing.each { |i| done[i] = yield(items[i]) }
    done
  end

  # [results, the positions of the items that have none]. here: this process takes items too. gc: false turns the collector
  # off in the other processes, for a block that allocates little: a collection marks, and so copies, the whole heap.
  def self.run(items, jobs, here: true, gc: true, &work)
    done = Array.new(items.size)
    have = Array.new(items.size, false)
    jobs = items.size if jobs > items.size
    deal(items, jobs, here, gc, done, have, &work) if jobs > 1 && Process.respond_to?(:fork)
    [done, (0...items.size).reject { |i| have[i] }]
  end

  def self.deal(items, jobs, here, gc, done, have, &work)
    # several items to a number, when there are more than the queue holds
    step = (items.size + MOST_NUMBERS - 1) / MOST_NUMBERS
    queue, numbers = IO.pipe
    numbers.write((0...((items.size + step - 1) / step)).to_a.pack("N*"))
    numbers.close
    workers = []
    begin
      (here ? jobs - 1 : jobs).times do
        worker = start(items, step, queue, gc, &work)
        break if worker.nil? # (no more processes)
        workers << worker
      end
      take(items, step, queue) do |i|
        done[i] = yield(items[i])
        have[i] = true
      end if here
    ensure
      queue.close
      workers.each { |pid, pipe| collect(pid, pipe, done, have) }
    end
  end

  # The positions of the items that this process takes from the queue, one after another
  def self.take(items, step, queue)
    while true
      number = begin
        queue.readpartial(4)
      rescue EOFError
        nil
      end
      break if number.nil?
      first = number.unpack1("N") * step
      i = first
      while i < first + step && i < items.size
        yield i
        i += 1
      end
    end
  end

  # [its pid, the pipe of its results], or nil when there is no process to be had
  def self.start(items, step, queue, gc, &work)
    pipe, answer = IO.pipe
    begin
      pid = Process.fork do
        status = 1
        begin
          pipe.close
          GC.disable unless gc
          results = []
          take(items, step, queue) { |i| results << i << yield(items[i]) }
          answer.write(Marshal.dump(results))
          answer.close
          status = 0
        rescue StandardError => e
          $stderr.write("parallel_map: a worker failed: #{e.class}: #{e.message}\n")
        ensure
          exit!(status) # (the exit handlers are the maker's)
        end
      end
    rescue SystemCallError, NotImplementedError
      pipe.close
      answer.close
      return nil
    end
    answer.close
    [pid, pipe]
  end

  def self.collect(pid, pipe, done, have)
    pipe.binmode
    data = pipe.read
    pipe.close
    ended = Process.wait2(pid)[1]
    return if !ended.success? || data.empty?
    results = Marshal.load(data)
    j = 0
    while j < results.size
      done[results[j]] = results[j + 1]
      have[results[j]] = true
      j += 2
    end
  end
end
