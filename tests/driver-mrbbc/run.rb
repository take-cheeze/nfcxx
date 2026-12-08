# The driver's compiled helpers (scripts/nfcxx-mrbbc.rb): the launchers' stale lists agree with the driver's, and with each helper
# built, the driver's three hooks give the same answers through the executable as through the in-process Ruby.
#   ruby tests/driver-mrbbc/run.rb        (NFCXX_DRIVER_MRBBC_REQUIRE=1: a helper that is not built fails, else it is skipped)
root = File.expand_path("../..", __dir__)
require File.join(root, "scripts/nfcxx-body")
require File.join(root, "scripts/nfcxx-setup")

$pass = 0
$fail = 0
def expect(label, ok, detail = nil)
  if ok then $pass += 1 else $fail += 1; puts "FAIL #{label}#{detail ? ": #{detail}" : ""}" end
end

# 1. each launcher's `for source in ... do` list is the driver's list for that helper
NfcxxMrbbc::HELPERS.each_value do |helper|
  expect("#{helper.name}: script #{helper.script} exists", File.file?(File.join(root, "scripts", helper.script))) if helper.script
  (helper.build + helper.stale).each { |path| expect("#{helper.name}: #{path} exists", File.file?(File.join(root, path))) }
end
NfcxxMrbbc::HELPERS.each_key do |name|
  launcher = File.join(root, "scripts", name)
  next unless File.file?(launcher)   # helpers the driver runs in place of a planner script have no launcher
  text = File.read(launcher)
  list = text[/^for source in (.*?); do$/m, 1].to_s.gsub("\\\n", " ").split
  expect("#{name}: launcher sources", list.sort == NfcxxMrbbc.sources(name).sort,
        "only in launcher #{(list - NfcxxMrbbc.sources(name)).inspect}, only in driver #{(NfcxxMrbbc.sources(name) - list).inspect}")
end

# 2. the hooks, compiled against Ruby
def both(name, env_holder)
  %w[mrbbc ruby].map do |mode|
    var = NfcxxMrbbc::HELPERS.fetch(name).var
    old = ENV[var]
    ENV[var] = mode
    env_holder&.instance_variable_set(:@env, { var => mode })
    begin
      yield
    ensure
      old ? ENV[var] = old : ENV.delete(var)
    end
  end
end

require_all = ENV["NFCXX_DRIVER_MRBBC_REQUIRE"] == "1"
NfcxxMrbbc::HELPERS.each_key do |name|
  next if NfcxxMrbbc.fresh?(name)
  if require_all then expect("#{name}: built and fresh", false, "run ruby scripts/setup-mrbbc-scripts.rb --script=#{name}")
  else puts "skip #{name}: not built (ruby scripts/setup-mrbbc-scripts.rb --script=#{name})" end
end

if NfcxxMrbbc.fresh?("nfcxx-sanitize")
  ["", "undefined", "bounds,", ",bounds", "bounds,,null", "undefined,foo", "address", "null,", "thread"].product(%w[0 1]).each do |s, fs|
    a, b = both("nfcxx-sanitize", nil) { NfcxxSetup.sanitize_message(s, fs) }
    expect("sanitize #{s.inspect} #{fs}", a == b, "#{a.inspect} vs #{b.inspect}")
  end
end

if NfcxxMrbbc.fresh?("nfcxx-emit-hip")
  [[], ["-I", "-Iinc", "", "-O2", "-D", "-DX=1 2", "-Ufoo", "plan", "x\ny", "-L/x", "-include", "-iquote"]].each do |cflags|
    a, b = both("nfcxx-emit-hip", NfcxxBody) { NfcxxBody.hip_options(cflags) }
    expect("emit-hip #{cflags.size} words", a == b, "#{a.inspect} vs #{b.inspect}")
  end
end

if NfcxxMrbbc.fresh?("nfcxx-state-records")
  [[], [["only", []]], [["root", ["/r/x y"]], ["tmp", [""]], ["inputs", %w[a.cu b.cu]], ["", [""]], ["tmp", ["a\nb", "$HOME=1"]]]].each do |groups|
    a, b = both("nfcxx-state-records", NfcxxBody) { NfcxxBody.state_records(groups).b }
    expect("state records #{groups.size} groups", a == b, "#{a.inspect} vs #{b.inspect}")
  end
end

# pathb-ir-opt: scripts/pathb-cc.rb's passes (the default inline,hoist-pure set) through the executable and through CRuby give
# the same IR and status on every IR of tests/pathb-ir-opt
if NfcxxMrbbc.fresh?("pathb-ir-opt")
  require "open3"
  require "rbconfig"
  exe = NfcxxMrbbc.exe_path("pathb-ir-opt")
  passes = %w[--prune-unused --strip-leaf-eh --inline --hoist-pure --scope-facts --max-caller=30000 --shrink-eh-frames]
  Dir[File.join(root, "tests/pathb-ir-opt/**/*.ir")].sort.each do |ir|
    [passes, %w[--inline --sroa]].each do |args|
      out, _err, st = Open3.capture3(RbConfig.ruby, File.join(root, "scripts/pathb-ir-opt.rb"), *args, ir, binmode: true)
      got = NfcxxMrbbc.run(exe, [*args, ir])
      expect("pathb-ir-opt #{args.size} passes #{File.basename(ir)}", got && got[0] == out && got[2] == st.exitstatus,
             got ? "status #{got[2]} vs #{st.exitstatus}, #{got[0].bytesize} vs #{out.bytesize} bytes" : "not started")
    end
  end
end

puts "driver-mrbbc: #{$pass} passed, #{$fail} failed"
exit($fail.zero? ? 0 : 1)
