# frozen_string_literal: true
# The translator's functions lowered in several processes (scripts/monomir-to-pathb.rb, a first build: MONOMIR_PARTS).
# A file of its own, which the driver loads with -r into a CRuby translator and the translator built with mrbbc has in it
# (its runtime has fork, pipes and Marshal); without it the functions are lowered one after another.
module MonomirParallel
  # Lowers functions[i] for i in bodies with lower_one, in up to `jobs` processes, this one among them, and appends the lines
  # to `lines` in the functions' order. False when nothing was lowered. The share of a child that fails is lowered here.
  def self.lower(functions, bodies, jobs, lower_one, lines, asm_cache, lowered)
    return false unless Process.respond_to?(:fork)

    size = bodies.to_h { |i| [i, functions[i][:body].bytesize] }
    # (the largest function is one share at least: with it, more shares than this would end no sooner)
    jobs = [jobs, (size.values.sum.to_f / [size.values.max.to_i, 1].max).ceil].min
    return false if jobs < 2

    bins = Array.new(jobs) { [] }
    sizes = Array.new(jobs, 0)
    # (with the index: the shares, and so what a function is lowered after, are the same in every Ruby)
    bodies.sort_by { |i| [-size[i], i] }.each do |i|
      g = sizes.index(sizes.min)
      bins[g] << i
      sizes[g] += size[i]
    end
    start = lines.size
    noted = $array_types.dup
    literals = $literal_names.dup
    # [i, its lines, the array types that it notes first] for each function of a share
    share = lambda do |bin|
      bin.sort.map do |i|
        base = lines.size
        arrays = $array_types.size
        lower_one.call(functions[i])
        [i, lines[base..], $array_types.keys[arrays..]]
      end
    end
    mine, *others = bins
    children = others.map do |bin|
      reader, writer = IO.pipe
      begin
        pid = fork do
          reader.close
          out = share.call(bin)
          writer.binmode
          writer.write(Marshal.dump([out, $unknown_intrinsics, asm_cache && asm_cache.states, lowered && lowered.counts]))
          writer.close
          exit!(0)
        end
      rescue SystemCallError
        pid = nil # (no more processes: this one does the share)
      end
      writer.close
      [reader, pid, bin]
    end
    # (the largest function is in the first share: what it gives does not go through a pipe)
    done = share.call(mine)
    children.each do |reader, pid, bin|
      data = reader.binmode.read
      reader.close
      Process.wait(pid) if pid
      if pid && $?.success? && !data.empty?
        out, unknown, states, counts = Marshal.load(data)
      else   # (from what the child began with, for the same lines)
        $array_types = noted.dup
        $literal_names = literals.dup
        out = share.call(bin)
        unknown = states = counts = nil
      end
      done.concat(out)
      ($unknown_intrinsics ||= {}).merge!(unknown) if unknown
      asm_cache.merge_states(states) if asm_cache && states
      lowered.add_counts(counts) if lowered && counts
    end
    # What this process wrote and noted itself goes where the order of the functions has it.
    lines.slice!(start..)
    $array_types = noted
    seen = {}
    done.sort_by(&:first).each do |_, added, arrays|
      added.each do |l|
        if l.start_with?("(data \"strlit_", "(data \"bytelit_")
          next if seen[l]

          seen[l] = true
        end
        lines << l
      end
      arrays.each { |ty| $array_types[ty] = true }
    end
    true
  end

  # Calls work with 0 ... count, the last here and each other in a process of its own: for work whose result is a file.
  # True when every one is done; false when one failed (the caller then does them all).
  def self.each(count, work)
    return false unless Process.respond_to?(:fork)

    here = [count - 1]
    pids = []
    done = false
    begin
      (0...count - 1).each do |g|
        pids << fork do
          work.call(g)
          exit!(0)
        rescue StandardError => e
          $stderr.write("monomir-parallel: a worker failed: #{e.class}: #{e.message}\n")
          exit!(1)
        end
      rescue SystemCallError
        here << g # (no process to be had: this one does it)
      end
      here.each { |g| work.call(g) }
      done = true
    ensure
      # (waited for even when this process's own share raised)
      ok = pids.map { |pid| Process.wait2(pid)[1].success? }.all?
    end
    done && ok
  end
end
