#!/usr/bin/env ruby
# frozen_string_literal: true
# Persistent Ruby backend worker for mrustc-session.rb.
# Preloads monomir-to-pathb.rb and pathb-ssa-build once, then forks an isolated
# child per translate/ssa request so per-build state never leaks across builds.

require "open3"
require "rbconfig"

$stdout.sync = true
ROOT = File.expand_path("..", __dir__)

if defined?(RubyVM::YJIT) && RubyVM::YJIT.respond_to?(:enable) && ENV["PATHB_SSA_NO_YJIT"].to_s.empty?
  RubyVM::YJIT.enable
end

$monomir_preload_only = true
$pathb_ssa_build_preload_only = true
load File.join(ROOT, "scripts", "pathb-ssa-build")
load File.join(ROOT, "scripts", "monomir-to-pathb.rb")
%w[monomir-std monomir-scalarize monomir-loops monomir-inline monomir-drops
   monomir-alloc monomir-offset monomir-vector monomir-copies monomir-loads
   monomir-bytes monomir-function-cache].each do |mod|
  require File.join(ROOT, "scripts", mod)
end
MONOMIR_MAIN = method(:main)

$pathb_ssa_source_digest = begin
  d = Digest::SHA256.new
  %w[pathb-ssa-build pathb-ssa.rb pathb-egraph.rb pathb-ssa-qbe.rb pathb-nothrow.rb pathb-function-cache.rb].each do |name|
    d << Digest::SHA256.file(File.join(ROOT, "scripts", name)).digest
  end
  d.digest
end

def probe_bsf
  target = ENV["PATHB_QBE_TARGET"]
  target = RbConfig::CONFIG["host_cpu"] if target.to_s.empty?
  return "0" unless target.start_with?("amd64", "x86_64")

  qbe = ENV["NFCXX_QBE"]
  qbe = File.join(ROOT, "build", "qbe", "qbe") if qbe.to_s.empty?
  _, _, st = Open3.capture3(qbe, "-t", "amd64_sysv", "-",
                            stdin_data: "function l $probe(l %x) {\n@start\n %n =l xbsf %x\n ret %n\n}\n")
  st.success? ? "1" : "0"
rescue SystemCallError
  "0"
end

BSF_SUPPORTED = probe_bsf
GC.compact if GC.respond_to?(:compact)

def read_request(io)
  count = io.gets("\0")
  return nil unless count

  n = Integer(count.chomp("\0"))
  Array.new(n) do
    field = io.gets("\0")
    abort "mrustc-backend-session: truncated request" unless field
    field.chomp("\0")
  end
end

def set_or_delete_env(key, val)
  if val.empty?
    ENV.delete(key)
  else
    ENV[key] = val
  end
end

def run_forked(err_log)
  pid = fork do
    $stdin.reopen(File::NULL, "r")
    $stdout.reopen(File::NULL, "w")
    unless err_log.empty?
      $stderr.reopen(err_log, "a")
      STDERR.reopen(err_log, "a")
    end
    yield
    exit(0)
  end
  _, status = Process.wait2(pid)
  status.exitstatus || 1
end

while (fields = read_request($stdin))
  cmd = fields.shift
  case cmd
  when "bsf"
    puts BSF_SUPPORTED
  when "translate"
    err_log, vec, bsf, cache_dir, cache_log, fn_cache, obj_cache, as_path, partial_ld, *args = fields
    rc = run_forked(err_log) do
      ENV["MRUSTC_MONOMIR_VECTORIZE"] = vec
      ENV["MRUSTC_MONOMIR_BSF"] = bsf
      ENV.delete("NFCXX_ASM_CACHE")
      set_or_delete_env("NFCXX_CACHE", cache_dir)
      set_or_delete_env("NFCXX_CACHE_LOG", cache_log)
      set_or_delete_env("MRUSTC_AS", as_path)
      set_or_delete_env("MRUSTC_PARTIAL_LD", partial_ld)
      Object.send(:remove_const, :MonomirFunctionCache) if fn_cache != "1" && defined?(MonomirFunctionCache)
      require_relative "pathb-object-cache" if obj_cache == "1"
      exit(MONOMIR_MAIN.call(args))
    end
    puts rc
  when "ssa"
    err_log, cache_dir, cache_log, fn_cache, obj_cache, parallel, jobs, as_path, partial_ld, *args = fields
    rc = run_forked(err_log) do
      set_or_delete_env("NFCXX_CACHE", cache_dir)
      set_or_delete_env("NFCXX_CACHE_LOG", cache_log)
      set_or_delete_env("NFCXX_SSA_JOBS", jobs)
      ENV.delete("NFCXX_ASM_CACHE")
      set_or_delete_env("MRUSTC_AS", as_path)
      set_or_delete_env("MRUSTC_PARTIAL_LD", partial_ld)
      require_relative "pathb-function-cache" if fn_cache == "1"
      require_relative "pathb-object-cache" if obj_cache == "1"
      require_relative "pathb-ssa-parallel" if parallel == "1"
      exit(pathb_ssa_build_main(args))
    end
    puts rc
  when "compile"
    err_log, vec, cache_dir, cache_log, tr_fn_cache, ssa_fn_cache, obj_cache, ssa_jobs, as_path, partial_ld, mir_file, ir_file, s_file, *extra_args = fields
    sep = extra_args.index("--") || extra_args.size
    own_args = extra_args[0...sep]
    ssa_flags = extra_args[(sep + 1)..] || []
    rc = run_forked(err_log) do
      ENV["MRUSTC_MONOMIR_VECTORIZE"] = vec
      ENV["MRUSTC_MONOMIR_BSF"] = BSF_SUPPORTED
      set_or_delete_env("NFCXX_CACHE", cache_dir)
      set_or_delete_env("NFCXX_CACHE_LOG", cache_log)
      set_or_delete_env("NFCXX_SSA_JOBS", ssa_jobs)
      set_or_delete_env("MRUSTC_AS", as_path)
      set_or_delete_env("MRUSTC_PARTIAL_LD", partial_ld)
      require_relative "pathb-object-cache" if obj_cache == "1"
      Object.send(:remove_const, :MonomirFunctionCache) if tr_fn_cache != "1" && defined?(MonomirFunctionCache)
      # The assembly cache needs both steps' hooks: the translator leaves functions out that the SSA step appends.
      if tr_fn_cache == "1" && ssa_fn_cache == "1" && obj_cache != "1" && ENV["NFCXX_NO_ASM_CACHE"].to_s.empty?
        ENV["NFCXX_ASM_CACHE"] = File.dirname(mir_file)
      else
        ENV.delete("NFCXX_ASM_CACHE")
      end
      tr_rc = MONOMIR_MAIN.call([*own_args, mir_file, ir_file])
      exit(tr_rc) if tr_rc != 0
      # Match mrustc-monomir.sh: only run parallel SSA when IR is large enough.
      use_parallel = File.size(ir_file) >= 262_144 && ssa_jobs != "1"
      require_relative "pathb-function-cache" if ssa_fn_cache == "1"
      require_relative "pathb-ssa-parallel" if use_parallel
      exit(pathb_ssa_build_main([*ssa_flags, "-o", s_file, ir_file]))
    end
    puts rc
  else
    puts 2
  end
end
