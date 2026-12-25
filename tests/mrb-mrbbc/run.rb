# scripts/mrb.rb's native builds (scripts/nfcxx-mrbbc.rb: MRB_SCRIPT_LIST, pathb-qbe-emit and pathb-ir-opt): the table
# agrees with the scripts and the native worlds,
# NFCXX_MRB_BACKEND picks as documented, and each built script, run through scripts/mrb.rb, gives CRuby's stdout, stderr and
# exit status on its inputs.
#   ruby tests/mrb-mrbbc/run.rb
# MRB_MRBBC_REQUIRE=NAME,... : those scripts must be built and fresh (else a script that is not built is skipped).
require "open3"
require "rbconfig"
root = File.expand_path("../..", __dir__)
require File.join(root, "scripts/nfcxx-mrbbc")

$pass = 0
$fail = 0
def expect(label, ok, detail = nil)
  if ok then $pass += 1 else $fail += 1; puts "FAIL #{label}#{detail ? ": #{detail}" : ""}" end
end

# 1. every script is built from itself alone (pathb-ssa: and its entry, ENTRIES), and its world is on the native list (so its
# whole corpus passes natively)
NAMES = NfcxxMrbbc::MRB_SCRIPT_LIST.map(&:name) + %w[pathb-qbe-emit pathb-ir-opt]
# a script that is also a library, whose `if $0 == __FILE__` main does not run natively: the entry the build adds after it
ENTRIES = { "pathb-ssa" => "scripts/pathb-ssa-main.rb" }.freeze
worlds = File.readlines(File.join(root, "tests/bc2cpp/worlds-mrbbc.list")).map { |l| l.split.first }.compact
NAMES.each do |name|
  helper = NfcxxMrbbc::BUILDS.fetch(name)
  build = ["scripts/#{name}.rb", *ENTRIES[name]]
  expect("#{name}: built from #{build.join(" and ")}", helper.build == build && helper.script == "#{name}.rb" &&
         helper.status == ENTRIES.key?(name), helper.build.inspect)
  expect("#{name}: on worlds-mrbbc.list", worlds.include?(name.tr("-", "_")))
end
ENTRIES.each_value { |entry| expect("#{entry} exists", File.file?(File.join(root, entry))) }
expect("--all builds the scripts that the driver runs: each is one of mrb.rb's", (NfcxxMrbbc::DRIVER_SCRIPTS - NfcxxMrbbc::MRB_SCRIPT_LIST.map(&:name)).empty?)
expect("--all leaves mrb.rb's scripts out", (NfcxxMrbbc::HELPERS.keys & NfcxxMrbbc::MRB_SCRIPT_LIST.map(&:name)).empty?)

# 2. the backend choice
qbe_emit = File.join(root, "scripts/pathb-qbe-emit.rb")
expect("ruby mode runs CRuby", NfcxxMrbbc.mrb_exe(qbe_emit, { "NFCXX_MRB_BACKEND" => "ruby" }).nil?)
expect("auto: an unlisted script is interpreted", NfcxxMrbbc.mrb_exe(File.join(root, "scripts/qbe-prep.rb"), {}).nil?)
expect("auto: a listed name outside scripts/ is interpreted", NfcxxMrbbc.mrb_exe("/nonexistent/pathb-qbe-emit.rb", {}).nil?)
[[{ "NFCXX_MRB_BACKEND" => "fast" }, qbe_emit, /must be auto, ruby or mrbbc/],
 [{ "NFCXX_MRB_BACKEND" => "mrbbc" }, File.join(root, "scripts/qbe-prep.rb"), /has no native build/]].each do |env, script, message|
  NfcxxMrbbc.mrb_exe(script, env)
  expect("#{env.values.first} #{File.basename(script)}: refused", false, "no refusal")
rescue NfcxxMrbbc::Unavailable => e
  expect("#{env.values.first} #{File.basename(script)}: refused", e.message.match?(message), e.message)
end
out, err, st = Open3.capture3({ "NFCXX_MRB_BACKEND" => "fast", "MRB" => nil }, RbConfig.ruby, File.join(root, "scripts/mrb.rb"), qbe_emit)
expect("mrb.rb: a bad NFCXX_MRB_BACKEND exits 1", st.exitstatus == 1 && out.empty? && err.include?("must be auto, ruby or mrbbc"),
       "#{st.exitstatus} #{err.inspect}")
# a script with no native build runs under CRuby
egraph = File.join(root, "scripts/pathb-egraph.rb")
want = Open3.capture3(RbConfig.ruby, egraph)
got = Open3.capture3({ "MRB" => nil, "NFCXX_MRB_BACKEND" => nil }, RbConfig.ruby, File.join(root, "scripts/mrb.rb"), egraph)
expect("mrb.rb: pathb-egraph.rb runs under CRuby", got[0] == want[0] && got[1] == want[1] && got[2].exitstatus == want[2].exitstatus,
       "#{got.inspect} vs #{want.inspect}")
# --which: the native build mrb.rb would run, or nothing
which = ->(script, env = {}) { Open3.capture3({ "MRB" => nil, "NFCXX_MRB_BACKEND" => nil }.merge(env), RbConfig.ruby,
                                              File.join(root, "scripts/mrb.rb"), "--which", script) }
out, _, st = which.call(egraph)
expect("mrb.rb --which: a script with no native build prints nothing", st.success? && out.empty?, out.inspect)
ssa = File.join(root, "scripts/pathb-ssa.rb")
out, _, st = which.call(ssa)
want = NfcxxMrbbc.fresh?("pathb-ssa") ? "#{NfcxxMrbbc.exe_path("pathb-ssa")}\n" : ""
expect("mrb.rb --which pathb-ssa.rb: #{want.empty? ? "nothing (not built)" : "the native build"}", st.success? && out == want,
       out.inspect)
out, _, st = which.call(ssa, { "NFCXX_MRB_BACKEND" => "ruby" })
expect("mrb.rb --which under NFCXX_MRB_BACKEND=ruby prints nothing", st.success? && out.empty?, out.inspect)

# 3. each built script through scripts/mrb.rb against CRuby
ir = Dir[File.join(root, "tests/pathb-ir/*.ir")].sort
inputs = {
  "pathb-qbe-emit" => ir.map { |f| [f] } + [["--no-prune", ir.first]],
  "pathb-wasm-emit" => ir.first(20).map { |f| [f] },
  "pathb-wgsl-emit" => ir.first(20).map { |f| [f] },
  "pathb-borrowck" => ir.first(20).map { |f| [f] },
  "pathb-c-emit" => ir.first(20).map { |f| [f] },
  # the print, --check and --run modes (the SSA cases with their .args), the usage line, and an unknown flag
  "pathb-ssa" => begin
    cases = Dir[File.join(root, "tests/pathb-ssa/cases/*.ir")].sort
    runs = cases.flat_map do |f|
      args = f.sub(/\.ir\z/, ".args")
      next [] unless File.file?(args)

      File.readlines(args).map { |l| l.split("=>").first.split }.reject(&:empty?).map { |a| ["--run", *a, f] }
    end
    (cases + ir.first(20)).map { |f| [f] } + ir.first(20).map { |f| ["--check", f] } + runs +
      [["--check"], ["--bogus", ir.first]]
  end,
}
required = ENV.fetch("MRB_MRBBC_REQUIRE", "").split(",")
(required - NAMES).each { |name| expect("MRB_MRBBC_REQUIRE #{name}", false, "not a native script") }
NAMES.each do |name|
  unless NfcxxMrbbc.fresh?(name)
    if required.include?(name) then expect("#{name}: built and fresh", false, "run ruby scripts/setup-mrbbc-scripts.rb --script=#{name}")
    else puts "skip #{name}: not built (ruby scripts/setup-mrbbc-scripts.rb --script=#{name})" end
    next
  end
  script = File.join(root, "scripts", "#{name}.rb")
  expect("#{name}: mrb.rb picks the native build", NfcxxMrbbc.mrb_exe(script, {}) == NfcxxMrbbc.exe_path(name))
  var = NfcxxMrbbc::BUILDS.fetch(name).var
  expect("#{name}: #{var}=ruby interprets", NfcxxMrbbc.mrb_exe(script, { var => "ruby" }).nil?)
  # every script: no arguments, and a missing input; the Path B emitters: real IR as well
  cases = [[], [File.join(root, "tests/mrb-mrbbc/no-such-input.ir")]] + inputs.fetch(name, [])
  cases.each do |args|
    want = Open3.capture3(RbConfig.ruby, script, *args, chdir: root, binmode: true)
    got = Open3.capture3({ "NFCXX_MRB_BACKEND" => "mrbbc", "MRB" => nil }, RbConfig.ruby, File.join(root, "scripts/mrb.rb"), script,
                         *args, chdir: root, binmode: true)
    # an uncaught exception: compiled code has no locations or backtrace, and its message wording can differ by Ruby version, so
    # its class is compared (the worlds' corpora compare whole messages on the inputs they cover)
    crash = want[1][/\(([A-Z][\w:]*)\)$/, 1] if want[2].exitstatus == 1
    got_err = crash ? got[1][/\(([A-Z][\w:]*)\)$/, 1] : got[1]
    same = want[0] == got[0] && (crash || want[1]) == got_err && want[2].exitstatus == got[2].exitstatus
    expect("#{name} #{args.map { |a| File.basename(a) }.join(" ")}", same,
           "status #{want[2].exitstatus} vs #{got[2].exitstatus}; stdout #{want[0] == got[0] ? "same" : "differs"}; " \
           "stderr #{want[1] == got[1] ? "same" : "#{want[1][0, 200].inspect} vs #{got[1][0, 200].inspect}"}")
  end
end

puts "mrb-mrbbc: #{$pass} passed, #{$fail} failed"
exit($fail.zero? ? 0 : 1)
