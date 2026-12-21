#!/usr/bin/env ruby
# CLI driver for Path B proof verification (Ruby; self-hosted prover or optional Lean 4).
require "open3"
require_relative "ir_parse"
require_relative "lean_prover"
require_relative "self_prover"
require_relative "spec"
require_relative "symexec"
require_relative "target"

module PathbProof
  module Driver
    ROOT = File.expand_path("../../..", __dir__)
    PATHB_DUMP = File.join(ROOT, "scripts", "pathb-dump.rb")
    CONTRACT_HEADER = File.join(ROOT, "lib", "proof_cpp_contract.h")

    def self.emit_pathb_ir(source, std, extra_args, include_contract_header)
      ruby = ENV["RUBY"].to_s.empty? ? "ruby" : ENV["RUBY"]
      cmd = [ruby, PATHB_DUMP, "--ir", "--proof", "-std=#{std}"]
      cmd.push("-include", CONTRACT_HEADER) if include_contract_header && File.file?(CONTRACT_HEADER)
      cmd.concat(extra_args)
      cmd << source
      out, err, status = Open3.capture3(*cmd)
      unless status.success?
        warn "pathb-proof: front end failed on #{source}:\n#{err}"
        exit 1
      end
      out
    end

    def self.find_lock_cycle(edges)
      adj = Hash.new { |h, k| h[k] = [] }
      edges.each { |a, b| adj[a] << b }
      state = {}
      parent = {}

      dfs = lambda do |u|
        state[u] = 1
        adj[u].each do |v|
          if state[v] == 1
            cyc = [v, u]
            cur = u
            while cur != v && parent.key?(cur)
              cur = parent[cur]
              cyc << cur
            end
            return cyc.reverse
          elsif state[v].nil? || state[v] == 0
            parent[v] = u
            res = dfs.call(v)
            return res if res
          end
        end
        state[u] = 2
        nil
      end

      adj.keys.each do |node|
        if state[node].nil? || state[node] == 0
          res = dfs.call(node)
          return res if res
        end
      end
      nil
    end

    def self.user_function?(func)
      return false if /\A_ZN?[KR]*(?:St|9__gnu_cxx|11__gnu_debug)\d*/.match?(func.name)
      return false if func.name.start_with?("_ZSt")
      return false if /\A_Z\d+__gthread/.match?(func.name)
      return false if %w[_ZnwmPv _ZnamPv _ZdlPvS_ _ZdaPvS_].include?(func.name)

      true
    end

    def self.verify_module(mod, specs_map, std: "c++17", only: nil, check_all: false, check_nan: false,
                           show_env: false, ir_text: "", emit_lean: nil, prover: "self", out: $stdout)
      target = TargetInfo.from_layout(mod.layout)
      lang = LanguageModel.new(std: std)
      env = Environment.new(target, lang)

      if show_env
        out.puts "── environment ──"
        env.describe.each { |line| out.puts "  #{line}" }
      end

      verifier = Verifier.new(mod, env, specs_map, check_nan: check_nan)
      all_lock_edges = []
      all_trusted = {}
      all_stdlib = {}
      collected = []
      any_failed = false

      mod.functions.each do |mname, func|
        selected = only && (only.include?(func.demangled) || only.include?(mname))
        next if !user_function?(func) && !selected
        next if only && !selected

        file_spec = specs_map[mname] || specs_map[func.demangled]
        src_spec = Spec.parse_contract_annotations(
          func.annotations, func.demangled, func.params.map { |p| [p.ty.to_s, p.name] }
        )
        merged = Spec.merge_specs(file_spec, src_spec)
        next if !check_all && merged.nil? && !only

        begin
          verifier.verify_function(func, merged)
        rescue UnsupportedConstruct => e
          out.puts "\n── function #{func.demangled} [#{mname}] ──\n  [unsupported] #{e}"
          any_failed = true
          next
        end

        all_lock_edges.concat(verifier.lock_edges)
        verifier.trusted_externs.each { |k| all_trusted[k] = true }
        verifier.used_stdlib.each { |k| all_stdlib[k] = true }
        collected << [func, file_spec, src_spec, verifier.obligations.dup, verifier.total_correctness, verifier.bounded_loops]
      end

      func_vcs = collected.map { |func, _, _, obs, _, _| [func, obs] }
      use_lean = (prover == "lean")
      vc_results = if func_vcs.empty?
                     {}
                   elsif use_lean
                     LeanProver.solve_obligations_lean(func_vcs, ir_text: ir_text, emit_lean_path: emit_lean)
                   else
                     SelfProver.solve_obligations_self(func_vcs)
                   end
      prover_label = use_lean ? "Lean 4" : "self-hosted"

      ob_cursor = 0
      collected.each do |func, file_spec, src_spec, obs, total_corr, bounded_loops|
        out.puts "\n── function #{func.demangled} [#{func.name}] ──"
        if src_spec && file_spec
          out.puts "  contracts from: specification file + source"
        elsif src_spec
          out.puts "  contracts from: source"
        elsif file_spec
          out.puts "  contracts from: specification file"
        end

        proved_n = 0
        refuted_n = 0
        unknown_n = 0
        failures = []
        obs.each do |ob|
          status, ce = vc_results.fetch(ob_cursor, ["unknown", {}])
          ob_cursor += 1
          case status
          when "proved" then proved_n += 1
          when "refuted"
            refuted_n += 1
            failures << [ob, status, ce]
          else
            unknown_n += 1
            failures << [ob, status, ce]
          end
        end

        out.puts "  verification conditions: #{obs.length} (proved #{proved_n} / refuted #{refuted_n} / unknown #{unknown_n})"
        failures.each do |ob, status, ce|
          loc_str = ob.loc ? " at #{ob.loc[0]}:#{ob.loc[1]}" : ""
          out.puts "  [#{status == 'refuted' ? 'counterexample' : 'unknown'}] #{ob.kind}#{loc_str}"
          out.puts "         #{ob.message}"
          unless ce.empty?
            ce_str = ce.keys.sort.map { |k| "#{k} = #{ce[k]}" }.join(", ")
            out.puts "         counterexample: #{ce_str}"
          end
        end

        if refuted_n > 0 || unknown_n > 0
          out.puts "  → not proved"
          any_failed = true
        elsif total_corr
          out.puts "  → proved (#{prover_label}): no undefined behaviour, always terminates, postconditions hold (total correctness)"
        elsif bounded_loops > 0
          out.puts "  → proved (#{prover_label}): no undefined behaviour, postconditions hold (bounded loop check)"
        else
          out.puts "  → proved (#{prover_label}): no undefined behaviour, postconditions hold (partial correctness)"
        end
      end

      cyc = find_lock_cycle(all_lock_edges)
      if cyc
        out.puts "\n── lock acquisition order ──"
        out.puts "  [counterexample] deadlock: the acquisition order has a cycle"
        out.puts "         #{cyc.join(' → ')}"
        any_failed = true
      end

      out.puts "\nContracts on functions without a body are assumed, not verified (trust boundary): #{all_trusted.keys.sort.join(', ')}" unless all_trusted.empty?
      out.puts "Standard library contracts applied: #{all_stdlib.keys.sort.join(', ')}" unless all_stdlib.empty?
      out.puts "pathb-proof: no functions with contracts (use --all to check all functions for UB)" if collected.empty? && !any_failed

      any_failed ? 1 : 0
    end

    def self.main(argv)
      std = "c++17"
      spec_opt = nil
      only = nil
      check_all = false
      check_nan = false
      show_env = false
      ir_file = false
      no_contract_header = false
      emit_lean = nil
      prover = "self"
      source = nil
      extra = []

      i = 0
      while i < argv.length
        arg = argv[i]
        case arg
        when "--all" then check_all = true
        when "--check-nan" then check_nan = true
        when "--env" then show_env = true
        when "--ir-file" then ir_file = true
        when "--no-contract-header" then no_contract_header = true
        when "--lean-kernel" then prover = "lean"
        when "--self-hosted", "--no-lean" then prover = "self"
        when /\A--prover=(.+)\z/ then prover = Regexp.last_match(1)
        when "--prover" then i += 1; prover = argv[i]
        when /\A--std=(.+)\z/ then std = Regexp.last_match(1)
        when "--std" then i += 1; std = argv[i]
        when /\A--spec=(.+)\z/ then spec_opt = Regexp.last_match(1)
        when "--spec" then i += 1; spec_opt = argv[i]
        when /\A--only=(.+)\z/ then only = Regexp.last_match(1).split(",").map(&:strip).reject(&:empty?)
        when "--only" then i += 1; only = argv[i].to_s.split(",").map(&:strip).reject(&:empty?)
        when /\A--emit-lean=(.+)\z/ then emit_lean = Regexp.last_match(1)
        when "--emit-lean" then i += 1; emit_lean = argv[i]
        when /\A-/ then extra << arg
        else
          if source.nil?
            source = arg
          else
            extra << arg
          end
        end
        i += 1
      end

      unless source
        warn "usage: pathb-proof SOURCE [--std=c++17] [--spec=FILE] [--only=F1,F2] [--all] [--check-nan] [--env] [--ir-file] [--prover=self|lean] [--self-hosted] [--lean-kernel] [--emit-lean=FILE]"
        return 2
      end

      ir_text = ir_file ? File.read(source) : emit_pathb_ir(source, std, extra, !no_contract_header)
      mod = IRParse.parse_module(ir_text)

      specs_map = {}
      spec_path = spec_opt || source.sub(/\.[^.]*\z/, ".proof")
      if File.file?(spec_path)
        Spec.parse_spec_file(File.read(spec_path)).each { |fs| specs_map[fs.name] = fs }
      end

      verify_module(
        mod,
        specs_map,
        std: std,
        only: only,
        check_all: check_all,
        check_nan: check_nan,
        show_env: show_env,
        ir_text: ir_text,
        emit_lean: emit_lean,
        prover: prover
      )
    end
  end
end

exit(PathbProof::Driver.main(ARGV)) if $PROGRAM_NAME == __FILE__
