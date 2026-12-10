#!/usr/bin/env ruby
# frozen_string_literal: true

# A BC2CPP_SPECIALIZE plan (tools/bc2cpp/codegen_entry_specialize.rb) from measured costs and traced types: the methods
# whose generated `_impl` retires the most instructions, each with the parameters a type trace saw monomorphic.
#
#   ruby scripts/bc2cpp/specialize_plan.rb --cg PROFILE.cg [--sources DIR] [--top N] [--min-share F] [--refused LOG]...
#                                          [--out PLAN] TRACE...
#
#   PROFILE.cg  `nfcxx --profile-ir` counts of the generated code (callgrind format; docs/notes/profile-ir.md), e.g.
#               tools/optcarrot_probe/compiled_run.rb with OPTCARROT_PROFILE_IR=FILE. Self Ir is summed per function.
#   --sources   the generated C++ those counts are of (OPTCARROT_KEEP_DIR): lines inside an `_impl` body count for that
#               method even where the compiler inlined it into a caller (without it, a fully inlined method has no Ir).
#   TRACE       BC2CPP_TRACE_TYPES dumps (tools/bc2cpp/param_trace.rb): PARAM_SITE rows name the method and its `_impl`.
#   --refused   bc2cpp's stderr of an earlier plan run: methods it kept generic ("specialize: X stays generic: why") are
#               left out, so the next plan fills their places.
#
# A parameter is planned when every traced call passed one class (no overflow), that class has an exact entry test
# (Integer, Float, Array, Hash, String, Range, or a program class; never nil, a Symbol, a boolean or a singleton), and
# its static fact does not already prove that class (the specialized body would equal the generic one). A method is a
# candidate only when all its traced parameters are required positionals (the specializer's first cut) and it is a
# method, not a block. The rest of the specializer's refusals (nested blocks, rescue, core methods, native parameters)
# are not visible in a trace; bc2cpp prints them and --refused feeds them back.

require 'optparse'
require 'set'

module SpecializePlan
  EXACT_CORE = %w[Integer Float Array Hash String Range].freeze
  NO_TEST = %w[NilClass Symbol TrueClass FalseClass Object BasicObject Kernel Comparable Enumerable Numeric Proc Class
               Module].freeze
  # static fact kinds (param_trace.rb method_infos) and the class each proves, for the facts that prove exactly one.
  TOKEN_CLASS = { 'INT' => 'Integer', 'FLT' => 'Float', 'ARR' => 'Array', 'HSH' => 'Hash', 'STR' => 'String',
                  'RNG' => 'Range', 'NIL' => 'NilClass' }.freeze

  module_function

  # { function name (without its parameter list) => self Ir } from a callgrind file. A cost line after `calls=` is
  # the call's inclusive cost, not the caller's own. fn= and cfn= share one compressed-name table, as fl=, fi= and fe=
  # share another.
  #
  # ranges ({ source basename => [[first, last, impl], ...] }, impl_ranges): a cost line whose source line lies in the
  # body of a generated `_impl` counts for that function wherever it was compiled, so a method the compiler inlined
  # into its callers keeps its own cost; any other line (a runtime helper inlined into a method, say) counts for the
  # function it ran in.
  def self_ir(path, ranges = {})
    names = {}
    files = {}
    totals = Hash.new(0)
    fn = nil
    fl = cur = nil
    after_calls = false
    File.foreach(path) do |line|
      case line
      when /\Acfn=\((\d+)\) (.*)$/
        names[Regexp.last_match(1)] = Regexp.last_match(2)
      when /\Afn=\((\d+)\)(?: (.*))?$/
        names[Regexp.last_match(1)] = Regexp.last_match(2) if Regexp.last_match(2)
        fn = base_name(names.fetch(Regexp.last_match(1)))
        cur = fl
      when /\A(fl|fi|fe)=\((\d+)\)(?: (.*))?$/
        files[Regexp.last_match(2)] = File.basename(Regexp.last_match(3)) if Regexp.last_match(3)
        cur = files[Regexp.last_match(2)]
        fl = cur if Regexp.last_match(1) == 'fl'
      when /\Acalls=/
        after_calls = true
      when /\A(\d+) (\d+)$/
        if after_calls
          after_calls = false
        elsif fn
          owner = range_owner(ranges[cur], Integer(Regexp.last_match(1))) || fn
          totals[owner] += Integer(Regexp.last_match(2))
        end
      end
    end
    totals
  end

  IMPL_HEAD = /\A(?:BC2CPP_\w+ )?(?:\[\[maybe_unused\]\] )?(?:static )?mrb_value ([\w$]+_impl)\(mrb_state\* M\b.*\) \{\s*\z/

  # { source basename => [[first line, last line, impl], ...] } of the generated sources in an OPTCARROT_KEEP_DIR (or
  # any directory): every `_impl` definition, from its header to the first `}` in column 0.
  def impl_ranges(dir)
    Dir[File.join(dir, '**', '*.{cpp,cxx,cc,h}')].each_with_object({}) do |path, out|
      rows = []
      open = nil
      File.foreach(path).with_index(1) do |text, n|
        if open.nil? && (m = IMPL_HEAD.match(text))
          open = [n, m[1]]
        elsif open && text.start_with?('}')
          rows << [open[0], n, open[1]]
          open = nil
        end
      end
      out[File.basename(path)] = rows unless rows.empty?
    end
  end

  def range_owner(rows, line)
    return nil unless rows

    index = (rows.bsearch_index { |first, _, _| first > line } || rows.size) - 1
    return nil if index.negative?

    first, last, impl = rows[index]
    line.between?(first, last) ? impl : nil
  end

  # `Foo_bar_impl(mrb_state*, mrb_value)` -> `Foo_bar_impl`; a clone suffix (` [clone .x]`) goes too, and so does the
  # namespace of a function with internal linkage (`_INTERNAL_12_register_cxx_a82aaffa::Foo_bar_impl`).
  def base_name(demangled)
    demangled.sub(/\(.*\z/m, '').sub(/\A\001/, '').strip.split('::').last.to_s
  end

  # { impl => { method:, params: [{ name:, kind:, index:, calls:, overflow:, classes: {}, static: }] } }, methods only.
  def traced_methods(paths)
    sites = {}
    methods = {}
    paths.each do |path|
      File.foreach(path) do |raw|
        f = raw.chomp.split("\t", -1)
        case f[0]
        when 'PARAM_SITE'
          next unless f[7] == 'method'

          m = methods[f[6]] ||= { method: f[5], params: {} }
          p = m[:params][[f[8], f[9].to_i, f[10]]] ||= { kind: f[8], index: f[9].to_i, name: f[10], calls: 0,
                                                        overflow: 0, classes: Hash.new(0), static: f[11] }
          p[:calls] += f[3].to_i
          p[:overflow] += f[4].to_i
          sites[[f[1], f[2]]] = p
        when 'PARAM_CLASS'
          (p = sites[[f[1], f[2]]]) && p[:classes][f[3]] += f[4].to_i
        end
      end
    end
    methods.transform_values { |m| m.merge(params: m[:params].values.sort_by { |p| p[:index] }) }
  end

  # The class a static fact already proves exactly, or nil (param_trace.rb's "kind=value" facts, `none...` for none).
  def proven_classes(static)
    return [] if static.to_s.start_with?('none')

    static.split(',').filter_map do |fact|
      kind, value = fact.split('=', 2)
      case kind
      when 'argtypes', 'annot' then { 'fixnum' => 'Integer', 'symbol' => 'Symbol' }[value]
      when 'entryfix' then 'Integer'
      when 'classarg' then value
      when 'numeric', 'pool'
        tokens = value.to_s.split('|')
        tokens.size == 1 ? (TOKEN_CLASS[tokens.first] || tokens.first.delete_prefix('FILE:')) : nil
      end
    end
  end

  def exact_testable?(klass)
    return true if EXACT_CORE.include?(klass)
    return false if NO_TEST.include?(klass) || klass.include?('#<') || klass.end_with?('.singleton')

    klass.match?(/\A[A-Z]\w*(::[A-Z]\w*)*\z/)
  end

  # [[param, Class], ...] worth assuming, or why the method is not a candidate.
  def assumptions(params)
    return 'not all parameters are required positionals' unless params.all? { |p| p[:kind] == 'req' }

    picks = params.filter_map do |p|
      next if p[:calls].zero? || p[:overflow].positive? || p[:classes].size != 1

      klass = p[:classes].keys.first
      next unless exact_testable?(klass)
      next if proven_classes(p[:static]).include?(klass)

      [p[:name], klass]
    end
    picks.empty? ? 'no monomorphic parameter without a static proof' : picks
  end

  # Methods named in "bc2cpp: specialize: Owner#name stays generic: ..." lines.
  def refused(paths)
    paths.each_with_object(Set.new) do |path, set|
      File.foreach(path) { |line| set << Regexp.last_match(1) if line =~ /specialize: (\S+) stays generic:/ }
    end
  end

  # A method's own Ir: its `_impl`, and its specialized body when a profiled build had a plan (`_spec_impl`).
  def method_ir(costs, impl)
    costs.fetch(impl, 0) + costs.fetch(impl.sub(/_impl\z/, '_spec_impl'), 0)
  end

  # Plan rows, the costliest first: { method:, impl:, ir:, share:, params: }, and the skipped ones with their reason.
  def plan(costs, traced, top:, min_share:, refused: Set.new)
    total = costs.values.sum
    rows = []
    skipped = []
    traced.sort_by { |impl, m| [-method_ir(costs, impl), m[:method]] }.each do |impl, m|
      ir = method_ir(costs, impl)
      share = total.zero? ? 0.0 : ir.to_f / total
      break if rows.size >= top || share < min_share

      why = refused.include?(m[:method]) ? 'refused by bc2cpp in an earlier run' : nil
      picks = why ? why : assumptions(m[:params])
      if picks.is_a?(String)
        skipped << { method: m[:method], impl: impl, ir: ir, share: share, why: picks }
      else
        rows << { method: m[:method], impl: impl, ir: ir, share: share, params: picks }
      end
    end
    [rows, skipped, total]
  end

  def render(rows, skipped, total, sources)
    out = +"# BC2CPP_SPECIALIZE plan written by scripts/bc2cpp/specialize_plan.rb from #{sources.join(', ')}\n"
    out << "# #{rows.size} methods; self Ir of the generated code: #{total}\n"
    rows.each do |r|
      out << format("# %s: %d Ir (%.2f%%)\n", r[:impl], r[:ir], 100 * r[:share])
      out << "#{r[:method]} #{r[:params].map { |name, klass| "#{name}=#{klass}" }.join(' ')}\n"
    end
    skipped.each { |s| out << format("# skipped %s (%d Ir, %.2f%%): %s\n", s[:method], s[:ir], 100 * s[:share], s[:why]) }
    out
  end

  def run(argv)
    options = { top: 40, min_share: 0.0005, refused: [] }
    OptionParser.new do |o|
      o.banner = 'usage: specialize_plan.rb --cg PROFILE.cg [--sources DIR] [--top N] [--min-share F] [--refused LOG]... [--out PLAN] TRACE...'
      o.on('--cg FILE', 'nfcxx --profile-ir counts (callgrind format)') { |f| options[:cg] = f }
      o.on('--sources DIR', 'the generated sources the counts are of (OPTCARROT_KEEP_DIR)') { |d| options[:sources] = d }
      o.on('--top N', Integer, 'at most N methods (default 40)') { |n| options[:top] = n }
      o.on('--min-share F', Float, 'least share of the total self Ir (default 0.0005)') { |x| options[:min_share] = x }
      o.on('--refused FILE', "bc2cpp's stderr of a plan run (repeatable)") { |f| options[:refused] << f }
      o.on('--out FILE', 'the plan (default stdout)') { |f| options[:out] = f }
    end.parse!(argv)
    abort 'specialize_plan.rb: --cg FILE and at least one trace dump are needed' if options[:cg].nil? || argv.empty?

    ranges = options[:sources] ? impl_ranges(options[:sources]) : {}
    rows, skipped, total = plan(self_ir(options[:cg], ranges), traced_methods(argv), top: options[:top],
                                min_share: options[:min_share], refused: refused(options[:refused]))
    text = render(rows, skipped, total, [File.basename(options[:cg]), *argv.map { |a| File.basename(a) }])
    options[:out] ? File.write(options[:out], text) : $stdout.write(text)
    warn "specialize_plan: #{rows.size} methods planned, #{skipped.size} hot ones skipped"
  end
end

SpecializePlan.run(ARGV) if $PROGRAM_NAME == __FILE__
