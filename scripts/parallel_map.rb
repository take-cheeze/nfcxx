# frozen_string_literal: true

# A map over forked processes, for CRuby and for mrbbc's closed programs. The items are dealt out as the processes ask for
# them, first come first served (put the costliest first), and each process sends its results back with Marshal, so they are
# plain data. What the block changes in memory stays in the process that ran it.
#
# A program compiled by mrbbc with worker threads (docs/notes/mrbbc-ractor.md) runs the block on Ractors of that runtime
# instead (ParallelMap.threads?): they read the caller's objects where they are and their results are the caller's objects
# afterwards, with no process to start and nothing to copy. The items are dealt out in turn there (item i to job i modulo
# jobs). Such a block must change nothing but what it makes: the objects it reads are the caller's own, not a copy's.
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
    if jobs > 1 && threads?
      deal_threads(items, jobs, here, done, have, &work)
    elsif jobs > 1 && Process.respond_to?(:fork)
      deal(items, jobs, here, gc, done, have, &work)
    end
    [done, (0...items.size).reject { |i| have[i] }]
  end

  # Whether the Ractors are mrbbc's on threads, which share the caller's memory. CRuby has no Ractor.value_of (NoMethodError,
  # and no Ractor of its is started here); mrbbc's refuses nil (TypeError), and its Ractor.new raises NotImplementedError in
  # a runtime built without threads. PARALLEL_MAP_FORK: processes all the same.
  def self.threads?
    @threads = shared_ractors if @threads.nil?
    @threads
  end

  def self.shared_ractors
    return false unless ENV["PARALLEL_MAP_FORK"].nil?
    begin
      Ractor.value_of(nil)
      return false
    rescue TypeError
      nil
    rescue StandardError
      return false
    end
    Ractor.value_of(Ractor.new { true })
  rescue NotImplementedError, StandardError
    false
  end

  # A job's results: [position, result, ...] of the items first, first + jobs, ...
  def self.stride(items, first, jobs, work)
    results = []
    i = first
    while i < items.size
      results << i << work.call(items[i])
      i += jobs
    end
    results
  end

  def self.deal_threads(items, jobs, here, done, have, &work)
    others = here ? jobs - 1 : jobs
    ractors = (0...others).map { |k| Ractor.new { stride(items, k, jobs, work) } }
    lists = []
    begin
      lists << stride(items, others, jobs, work) if here
    ensure # (every Ractor's value is taken, whatever the block raised here)
      ractors.each do |r|
        lists << begin
          Ractor.value_of(r)
        rescue StandardError
          [] # (its items are the caller's to run again)
        end
      end
    end
    lists.each do |results|
      j = 0
      while j < results.size
        done[results[j]] = results[j + 1]
        have[results[j]] = true
        j += 2
      end
    end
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
