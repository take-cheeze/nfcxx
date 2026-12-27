#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Checks for scripts/pathb-ssa-build (docs/notes/pathb-ssa-build.md):
#   - a case that the emitter covers: the assembly, linked with a C driver, gives the .args results (status 0);
#   - a case with a function the emitter does not cover: status 3, the reason on stderr, and no assembly for that
#     function (the rest is still written);
#   - a usage error: status 2.
#
#   ruby tests/pathb-ssa-build/run.rb
#
require "open3"
require "rbconfig"
require "tmpdir"

ROOT = File.expand_path("../..", __dir__)
DRIVER = File.join(ROOT, "scripts/pathb-ssa-build")

def run_driver(*args)
  Open3.capture3(RbConfig.ruby, DRIVER, *args, chdir: ROOT)
end

def expected_inputs(args_file)
  File.readlines(args_file).map(&:strip).reject(&:empty?).map do |line|
    inp, want = line.split("=>").map(&:strip)
    [inp.split.map { |t| Integer(t, 10) }, Integer(want, 10)]
  end
end

failures = []

# 1. A covered case: the native results equal the .args expectations.
case_ir = File.join(ROOT, "tests/pathb-ssa/cases/ternary_set.ir")
cases = expected_inputs(case_ir.sub(/\.ir\z/, ".args"))
Dir.mktmpdir("pathb-ssa-build-test") do |dir|
  asm_path = File.join(dir, "case.s")
  _, err, st = run_driver("-o", asm_path, case_ir)
  if st.success?
    # The case's `main` is renamed so the C driver can provide its own main.
    asm = File.read(asm_path).gsub(/\bmain\b/, "case_main")
    File.write(asm_path, asm)
    params = Array.new(cases.first[0].size) { |i| "int a#{i}" }.join(", ")
    calls = cases.map { |inp, _| "  printf(\"%d\\n\", case_main(#{inp.join(', ')}));" }.join("\n")
    driver = File.join(dir, "drv.c")
    File.write(driver, "#include <stdio.h>\nint case_main(#{params});\nint main(void) {\n#{calls}\n  return 0;\n}\n")
    exe = File.join(dir, "prog")
    _, cc_err, cc_st = Open3.capture3("cc", driver, asm_path, "-o", exe)
    if cc_st.success?
      out, _, run_st = Open3.capture3(exe)
      got = out.split.map(&:to_i)
      want = cases.map(&:last)
      if run_st.success? && got == want
        puts "ok   covered case: #{got.inspect}"
      else
        failures << "covered case: native #{got.inspect}, want #{want.inspect}"
      end
    else
      failures << "covered case: cc failed: #{cc_err.lines.first}"
    end
  else
    failures << "covered case: status #{st.exitstatus}: #{err.lines.first}"
  end
end

# 2. A function the emitter does not cover: status 3, the reason named, the assembly still written.
partial_src = <<~IR
  (ir-module "p.cpp" (layout (short 2) (int 4) (long 8) (long_long 8) (pointer 8) (float 4) (double 8) (long_double 16)))
  (function "ld_id"
    (ret int)
    (params (param %0 "x" long_double))
    (return (const int 0)))
  (function "main"
    (ret int)
    (params (param %0 "n" int))
    (return (wadd int %0 (const int 1))))
IR
Dir.mktmpdir("pathb-ssa-build-test") do |dir|
  asm_path = File.join(dir, "partial.s")
  partial_ir = File.join(dir, "partial.ir")
  File.write(partial_ir, partial_src)
  _, err, st = run_driver("-o", asm_path, partial_ir)
  asm = File.exist?(asm_path) ? File.read(asm_path) : ""
  if st.exitstatus == 3 && err.include?("not emitted: ld_id: type long_double") && asm.include?("\nmain:") && !asm.include?("ld_id:")
    puts "ok   partial module: status 3, reason reported, the other function emitted"
  else
    failures << "partial module: status #{st.exitstatus}, stderr #{err.inspect}, main emitted #{asm.include?("\nmain:")}"
  end
end

# arm64: the type of a narrow parameter is in the IL, for the function to extend it (AAPCS64: its caller need not).
narrow_src = <<~IR
  (ir-module "n.cpp" (layout (short 2) (int 4) (long 8) (long_long 8) (pointer 8) (float 4) (double 8) (long_double 16)))
  (function "narrow"
    (ret int)
    (params (param %0 "a" signed_char) (param %1 "b" unsigned_short) (param %2 "c" bool) (param %3 "d" int))
    (return %3))
IR
Dir.mktmpdir("pathb-ssa-build-test") do |dir|
  ir = File.join(dir, "n.ir")
  il = File.join(dir, "n.ssa")
  File.write(ir, narrow_src)
  before = ENV.fetch("PATHB_QBE_TARGET", nil)
  ENV["PATHB_QBE_TARGET"] = "arm64"
  _, err, st = run_driver("--il=#{il}", "--il-only", "-o", File.join(dir, "n.s"), ir)
  ENV["PATHB_QBE_TARGET"] = before
  if st.success? && File.read(il).include?("$narrow(sb %p0, uh %p1, ub %p2, w %p3)")
    puts "ok   arm64: narrow parameters have their types in the IL"
  else
    failures << "arm64 narrow parameters: status #{st.exitstatus}, #{err.lines.first}#{File.exist?(il) ? File.read(il)[/^.*narrow.*$/] : ""}"
  end
end

# 3. Usage error.
_, _, st = run_driver
if st.exitstatus == 2
  puts "ok   no arguments: status 2"
else
  failures << "no arguments: status #{st.exitstatus}, want 2"
end

# 4. --safe needs -o: its runtime path goes to OUT.link beside the assembly (tests/pathb-ssa-build/safe covers the rest).
_, err, st = run_driver("--safe", File.join(ROOT, "tests/pathb-ssa/cases/ternary_set.ir"))
if st.exitstatus == 2
  puts "ok   --safe without -o: usage"
else
  failures << "--safe: status #{st.exitstatus}, stderr #{err.inspect}"
end

# 5. --long-double=trap: a function whose IR mentions long_double becomes an aborting stub (ud2), as pathb-qbe-emit.rb.
Dir.mktmpdir("pathb-ssa-build-ld") do |dir|
  asm_path = File.join(dir, "ld.s")
  _, err, st = run_driver("--long-double=trap", "-o", asm_path, File.join(ROOT, "tests/mruby/pathb-edge/r_longdouble.ir"))
  asm = File.exist?(asm_path) ? File.read(asm_path) : ""
  if st.exitstatus == 0 && asm.include?("main:") && asm.include?("ud2")
    puts "ok   --long-double=trap: the function is an aborting stub"
  else
    failures << "--long-double=trap: status #{st.exitstatus}, stderr #{err.inspect}, asm #{asm.inspect}"
  end
end

# 6. The Rust route's extensions of the driver (ruby -r): the function cache, filled by the first run and read by the second,
# and the parallel e-graph. The IL is the plain driver's. (tests/mrustc/run-cache.sh checks them with a real mrustc, which CI
# does not have.)
Dir.mktmpdir("pathb-ssa-build-hooks") do |dir|
  ir = File.join(dir, "sample.ir")
  File.write(ir, <<~IR)
    (ir-module "sample" (layout (short 2) (int 4) (long 8) (long_long 8) (pointer 8) (float 4) (double 8) (long_double 16)))
    (function "helper" (ret int) (params (param %a "a" int)) (static) (return (wadd int %a (const int 1))))
    (function "main" (ret int) (params) (let %0 int (call int &"helper" (const int 2))) (return %0))
  IR
  log = File.join(dir, "log")
  hooks = %w[pathb-function-cache.rb pathb-ssa-parallel.rb].map { |f| "-r#{File.join(ROOT, "scripts", f)}" }
  build = lambda do |out, *opts, **env|
    env = env.to_h { |k, v| [k.to_s, v] }
    _, err, st = Open3.capture3(env, RbConfig.ruby, *opts, DRIVER, "--il-only", "--il=#{File.join(dir, out)}", ir)
    st.success? ? File.read(File.join(dir, out)) : "status #{st.exitstatus}: #{err}"
  end
  plain = build.call("plain.il")
  runs = { "cache, first run" => [hooks[0]], "cache, second run" => [hooks[0]], "cache and parallel" => hooks, "parallel" => [hooks[1]] }
  runs.each do |what, opts|
    got = build.call("got.il", *opts, NFCXX_CACHE: File.join(dir, "cache"), NFCXX_CACHE_LOG: log)
    failures << "hooks (#{what}): #{got[0, 300]}" unless got == plain
  end
  hits = File.exist?(log) ? File.readlines(log).grep(/\Amrustc-ssa/).map { |l| l[/hits=(\d+)/, 1].to_i } : []
  if hits.size == 3 && hits[0].zero? && hits[1] > 0 && hits[2] == hits[1]
    puts "ok   the function cache and the parallel e-graph give the same IL"
  else
    failures << "hooks: cache hits #{hits.inspect}"
  end
end

# The switch of a computed goto is made from its table: with the same function and another table the cache has no answer.
Dir.mktmpdir("pathb-ssa-build-table") do |dir|
  text = File.read(File.join(ROOT, "tests", "pathb-ssa", "cases", "dispatch_table.ir"))
  turned = text.sub(/^\(global "tab\.1".*?(?=^\()/m) { |g| g.sub(/(\(scalar 8 .*?) (\d+)\)\)/) { "#{$1} #{$2.to_i + 1}))" } }
  failures << "table cache: the case has no table of main's to change" if turned == text
  hook = "-r#{File.join(ROOT, "scripts", "pathb-function-cache.rb")}"
  got = [text, turned, turned].map.with_index do |t, i|
    ir = File.join(dir, "t.ir")
    File.write(ir, t)
    [[], [hook]].map do |opts|
      _, err, st = Open3.capture3({ "NFCXX_CACHE" => File.join(dir, "cache") }, RbConfig.ruby, *opts, DRIVER, "--il-only", "--il=#{File.join(dir, "t.il")}", ir)
      st.success? ? File.read(File.join(dir, "t.il")) : "status #{st.exitstatus} (#{i}): #{err}"
    end
  end
  if got.all? { |plain, cached| plain == cached } && got[0][0] != got[1][0]
    puts "ok   the function cache's key has the table of a computed goto"
  else
    failures << "table cache: same as without it #{got.map { |a, b| a == b }}, another table another IL #{got[0][0] != got[1][0]}"
  end
end

# A function the converter cannot convert is not emitted, and that is reported (status 3), not left to the link.
Dir.mktmpdir do |dir|
  ir = File.join(dir, "u.ir")
  File.write(ir, <<~IR)
    (ir-module "u.cpp" (layout (short 2) (int 4) (long 8) (long_long 8) (pointer 8) (float 4) (double 8) (long_double 16)))
    (function "main" (ret int) (params) (set %1 (const int 3)) (return %1))
  IR
  _, err, st = Open3.capture3(RbConfig.ruby, DRIVER, "--il-only", "--il=#{File.join(dir, "u.il")}", ir)
  if st.exitstatus == 3 && err.include?("not emitted: main")
    puts "ok   a function that is not converted is reported"
  else
    failures << "unconverted function: status #{st.exitstatus}: #{err}"
  end
end

# 7. --obj: direct object emission via pathb-cg --obj (including trailing marker assembly), usage without -o, and status 3 refusal.
_, _, st = run_driver("--obj", case_ir)
if st.exitstatus == 2
  puts "ok   --obj without -o: status 2"
else
  failures << "--obj without -o: status #{st.exitstatus}, want 2"
end

if RbConfig::CONFIG["host_os"].include?("linux")
  Dir.mktmpdir("pathb-ssa-build-obj") do |dir|
    ir = File.join(dir, "obj.ir")
    File.write(ir, <<~IR)
      (ir-module "obj.cpp" (layout (short 2) (int 4) (long 8) (long_long 8) (pointer 8) (float 4) (double 8) (long_double 16)))
      (function "add_weak" (ret int) (params (param %0 "x" int)) (weak) (return (wadd int %0 (const int 7))))
      (function "call_weak" (ret int) (params (param %0 "x" int)) (let %1 int (call int &"add_weak" %0)) (return %1))
    IR
    obj_path = File.join(dir, "obj.o")
    _, err, st = run_driver("--obj", "-o", obj_path, ir)
    if st.success? && File.size?(obj_path)
      nm_out, = Open3.capture2("nm", obj_path)
      drv = File.join(dir, "drv.c")
      File.write(drv, "#include <stdio.h>\nint call_weak(int);\nint main(void) { printf(\"%d\\n\", call_weak(35)); return 0; }\n")
      exe = File.join(dir, "prog")
      _, cc_err, cc_st = Open3.capture3("cc", drv, obj_path, "-o", exe)
      if cc_st.success? && nm_out.include?(" W add_weak")
        out, _, run_st = Open3.capture3(exe)
        if run_st.success? && out.strip == "42"
          puts "ok   --obj: direct object emission with weak symbol links and runs"
        else
          failures << "--obj: run output #{out.inspect}, status #{run_st.exitstatus}"
        end
      else
        failures << "--obj: cc failed or weak symbol missing: #{cc_err.lines.first} nm=#{nm_out.inspect}"
      end
    else
      failures << "--obj: status #{st.exitstatus}: #{err.lines.first}"
    end

    # When qbe-as refuses an instruction in trailing asm, --obj propagates status 3 with a --obj diagnostic.
    bad_ir = File.join(dir, "bad.ir")
    hex = ".pathb_unsupported_directive_xyz\n".unpack1("H*")
    File.write(bad_ir, <<~IR)
      (ir-module "bad.cpp" (layout (short 2) (int 4) (long 8) (long_long 8) (pointer 8) (float 4) (double 8) (long_double 16)))
      (asm-decl #{hex})
      (function "f" (ret int) (params) (return (const int 0)))
    IR
    bad_obj = File.join(dir, "bad.o")
    _, bad_err, bad_st = run_driver("--obj", "-o", bad_obj, bad_ir)
    if bad_st.exitstatus == 3 && bad_err.include?("pathb-ssa-build: --obj:") && !File.exist?(bad_obj)
      puts "ok   --obj: qbe-as refusal propagates status 3"
    else
      failures << "--obj refusal: status #{bad_st.exitstatus}, stderr #{bad_err.inspect}, exists #{File.exist?(bad_obj)}"
    end
  end
end

failures.each { |m| puts "FAIL #{m}" }
puts failures.empty? ? "ok   pathb-ssa-build tests" : "FAIL pathb-ssa-build tests: #{failures.size} failure(s)"
exit(failures.empty? ? 0 : 1)
