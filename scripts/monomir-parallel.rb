# frozen_string_literal: true
# The translator's functions lowered in several processes (scripts/monomir-to-pathb.rb, a first build: MONOMIR_PARTS).
# A file of its own, which the driver loads with -r into a CRuby translator and the translator built with mrbbc has in it
# (its runtime has fork, pipes and Marshal); without it the functions are lowered one after another.
module MonomirParallel
  # Lowers functions[i] for i in bodies with lower_one, in `jobs` processes, and appends the lines to `lines` in the
  # functions' order. True when done; false when a child failed and nothing was appended.
  def self.lower(functions, bodies, jobs, lower_one, lines, asm_cache, lowered)
    return false unless Process.respond_to?(:fork)

  bins = Array.new(jobs) { [] }
  sizes = Array.new(jobs, 0)
  # (with the index: the shares, and so what a function is lowered after, are the same in every Ruby)
  bodies.sort_by { |i| [-functions[i][:body].bytesize, i] }.each do |i|
    g = sizes.index(sizes.min)
    bins[g] << i
    sizes[g] += functions[i][:body].bytesize
  end
  children = bins.map do |bin|
    reader, writer = IO.pipe
    pid = fork do
      reader.close
      out = bin.sort.map do |i|
        base = lines.size
        arrays = $array_types.size
        lower_one.call(functions[i])
        [i, lines[base..], $array_types.keys[arrays..]]
      end
      writer.binmode
      writer.write(Marshal.dump([out, $unknown_intrinsics, asm_cache && asm_cache.states, lowered && lowered.counts]))
      writer.close
      exit!(0)
    end
    writer.close
    [reader, pid]
  end
  results = children.map do |reader, pid|
    data = reader.binmode.read
    reader.close
    Process.wait(pid)
    $?.success? && !data.empty? ? Marshal.load(data) : nil
  end
  return false unless results.all?

  begin
    seen = {}
    results.flat_map(&:first).sort_by(&:first).each do |_, added, arrays|
      added.each do |l|
        if l.start_with?("(data \"strlit_", "(data \"bytelit_")
          next if seen[l]

          seen[l] = true
        end
        lines << l
      end
      arrays.each { |ty| $array_types[ty] = true }
    end
    results.each do |_, unknown, states, counts|
      ($unknown_intrinsics ||= {}).merge!(unknown) if unknown
      asm_cache.merge_states(states) if asm_cache && states
      lowered.add_counts(counts) if lowered && counts
    end
  end
    true
  end

  # Calls work with 0 ... count, the last here and each other in a process of its own: for work whose result is a file.
  # True when every one is done; false when one failed (the caller then does them all).
  def self.each(count, work)
    return false unless Process.respond_to?(:fork)

    pids = (0...count - 1).map do |g|
      fork do
        work.call(g)
        exit!(0)
      rescue StandardError
        exit!(1)
      end
    end
    work.call(count - 1)
    pids.map { |pid| Process.wait2(pid)[1].success? }.all?
  end
end
