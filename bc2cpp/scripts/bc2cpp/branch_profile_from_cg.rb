#!/usr/bin/env ruby
# frozen_string_literal: true

# BRANCH_PROFILE (tools/bc2cpp/branch_profile.rb, docs/notes/bc2cpp-branch-profile.md): the branch profile of a counting
# build. Its generated C++ came from bc2cpp with BC2CPP_BRANCH_MARKS=1, which puts each program branch on one line as
#
#   { if (C) { bc2cpp_br_t(); goto L; } bc2cpp_br_n(); } /* bc2cpp-br KEY */
#
# and was compiled with `nfcxx --profile-ir`. The .cg (callgrind format) records every direct call site's count with its
# file and line; the calls to bc2cpp_br_t on a marked line are the times the jump was taken, those to bc2cpp_br_n the
# times it fell through. A KEY on several lines (one branch compiled into several copies) gets their sum.
#
#   ruby branch_profile_from_cg.rb --sources DIR [--sources DIR ...] [-o PROFILE] FILE.cg ...
#
# DIR holds the marked sources the counted build compiled; a .cg file name is matched by its basename (the build's own
# copies are usually gone). The output, sorted by key, is what BC2CPP_BRANCH_PROFILE reads: `KEY TAKEN NOT_TAKEN`.
# A summary goes to stderr.
module BranchProfileFromCg
  PROBES = { 'bc2cpp_br_t' => 0, 'bc2cpp_br_n' => 1 }.freeze
  MARK = %r{/\* bc2cpp-br (\S+) \*/}

  module_function

  # [[file, line, callee, calls], ...] for every call record of `text` (callgrind format, name compression included).
  def call_records(text)
    names = Hash.new { |h, k| h[k] = {} }
    resolve = lambda do |kind, value|
      m = value.match(/\A\((\d+)\)(?: (.*))?\z/)
      return value unless m

      m[2] ? (names[kind][m[1]] = m[2]) : names[kind].fetch(m[1])
    end
    records = []
    fl = file = nil
    pending = callee = nil
    text.each_line(chomp: true) do |line|
      if pending
        records << [file, line.split.first.to_i, pending[0], pending[1]] if line.match?(/\A\d/)
        pending = nil
        next
      end
      case line
      when /\Afl=(.*)/ then fl = file = resolve.call(:file, ::Regexp.last_match(1))
      when /\A(?:fi|fe)=(.*)/ then file = resolve.call(:file, ::Regexp.last_match(1))
      when /\Afn=(.*)/
        resolve.call(:fn, ::Regexp.last_match(1))
        file = fl
      when /\Acf[il]=(.*)/ then resolve.call(:file, ::Regexp.last_match(1))
      when /\Acfn=(.*)/ then callee = resolve.call(:fn, ::Regexp.last_match(1))
      when /\Acalls=(\d+)/ then pending = [callee, ::Regexp.last_match(1).to_i]
      end
    end
    records
  end

  # basename => lines of the marked source.
  def source_lines(dirs)
    dirs.flat_map { |dir| Dir[File.join(dir, '**', '*.{cpp,cxx,cc,h,hxx}')] }.sort.each_with_object({}) do |path, table|
      table[File.basename(path)] ||= File.readlines(path, chomp: true)
    end
  end

  # [profile, stats]: KEY => [taken, not_taken] over every marked line, and what was matched.
  def profile(cg_texts, sources)
    counts = Hash.new { |h, k| h[k] = [0, 0] }
    stats = Hash.new(0)
    cg_texts.each do |text|
      call_records(text).each do |file, line, callee, calls|
        side = PROBES[callee] or next
        stats[:probe_records] += 1
        lines = sources[File.basename(file.to_s)]
        key = lines && lines[line - 1].to_s[MARK, 1]
        unless key
          stats[:unmatched] += 1
          next
        end
        counts[key][side] += calls
      end
    end
    # A marked line whose branch never ran has no call record: it reads as 0 0, as do the keys of the unmatched lines.
    sources.each_value do |lines|
      lines.each { |l| (k = l[MARK, 1]) && counts[k] }
    end
    stats[:keys] = counts.size
    stats[:ran] = counts.count { |_, (t, n)| (t + n).positive? }
    [counts, stats]
  end

  def format(counts)
    lines = counts.sort.map { |key, (taken, not_taken)| "#{key} #{taken} #{not_taken}\n" }
    "# bc2cpp branch profile: KEY TAKEN NOT_TAKEN (scripts/bc2cpp/branch_profile_from_cg.rb)\n#{lines.join}"
  end

  def main(argv)
    dirs = []
    out = nil
    files = []
    until argv.empty?
      arg = argv.shift
      case arg
      when '--sources' then dirs << argv.shift
      when '-o' then out = argv.shift
      else files << arg
      end
    end
    abort 'usage: branch_profile_from_cg.rb --sources DIR [-o PROFILE] FILE.cg ...' if dirs.empty? || files.empty?

    counts, stats = profile(files.map { |f| File.read(f) }, source_lines(dirs))
    text = format(counts)
    out ? File.write(out, text) : $stdout.write(text)
    warn "branch profile: #{stats[:keys]} branches marked, #{stats[:ran]} ran; #{stats[:probe_records]} probe call " \
         "records, #{stats[:unmatched]} on no marked line"
  end
end

BranchProfileFromCg.main(ARGV.dup) if $PROGRAM_NAME == __FILE__
