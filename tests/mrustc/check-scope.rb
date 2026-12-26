#!/usr/bin/env ruby
# A function's cache key covers what its lowering reads of the module (MonomirScope, scripts/monomir-function-cache.rb): every
# lookup in the module's tables is traced for every function of the test programs. And a change of the module changes the
# keys of the functions that can reach it, and no others.
require "tmpdir"
require "etc"
require "rbconfig"

Dir.chdir(File.expand_path("../..", __dir__))
require "./scripts/monomir-function-cache"
compiler = ENV.fetch("MRUSTC", "build/mrustc/src/bin/mrustc")
std = ENV.fetch("MRUSTC_STD", "build/mrustc/src/output-1.90.0")

# The records and the names they lead to, on a small module.
tables = lambda do |**change|
  { types: { "ZRBox" => { drop: "ZRglue", fields: [{ type: "&ZRInner" }] }, "ZRInner" => { size: 4 }, "ZROther" => { size: 8 } },
    statics: ["ZRstatic"], static_types: { "ZRstatic" => "[ZRInner; 2]" }, externs: { "ZRc__DOLLAR__1" => "c_name" },
    paths: { "<u8 as Show>::show" => "ZRshow" }, iterators: {}, drop_plans: { "ZRglue" => [["ZRfree", 0], ["ZRlast", 8]] },
    forwarders: { ["ZRwrap", "ZREnum", "0", "ZREnv", true] => "ZRcallee" },
    lines: ["fn ZRfree(&mut ZRFreed): ();", "fn ZRshow(&u8, ZRFmt): bool {", "fn main#(): () {", "fn ZRwrap(ZREnum): () {"] }.merge(change)
end
scope = MonomirScope.new(**tables.call)
{ "let a: ZRBox;" => %w[ZRBox ZRglue ZRInner ZRfree ZRFreed ZRlast], "=ZRstatic" => %w[ZRstatic ZRInner], "CALL ZRc$1" => %w[ZRc$1],
  "= fn <u8 as Show>::show;" => %w[ZRshow ZRFmt], "CALL ZRwrap(" => %w[ZRwrap ZREnum ZREnv ZRcallee], "u8" => [] }.each do |text, want|
  got = scope.names(text).sort
  abort "names of #{text}: #{got}, not #{want.sort}" unless got == want.sort
end
base = tables.call
digest = ->(change, text) { MonomirScope.new(**tables.call(**change)).digest(text) }
{ "a field's type" => [{ types: base[:types].merge("ZRInner" => { size: 5 }) }, "ZRBox"],
  "a type that comes" => [{ types: base[:types].merge("ZRFreed" => { size: 1 }) }, "ZRBox"],
  "a drop plan" => [{ drop_plans: { "ZRglue" => [["ZRfree", 0]] } }, "ZRBox"],
  "a static's type" => [{ static_types: { "ZRstatic" => "u8" } }, "=ZRstatic"],
  "a static that goes" => [{ statics: [] }, "=ZRstatic"],
  "a linked name" => [{ externs: {} }, "ZRc$1"],
  "a path's function" => [{ paths: { "<u8 as Show>::show" => "ZRother" } }, "= fn <u8 as Show>::show;"],
  "a forwarder" => [{ forwarders: {} }, "ZRwrap"],
  "a header" => [{ lines: base[:lines].map { |l| l.sub("&u8", "&u16") } }, "= fn <u8 as Show>::show;"] }.each do |what, (change, text)|
  abort "#{what} is not in the key" if digest.call(change, text) == scope.digest(text)
  abort "#{what} is in the key of a function that cannot reach it" unless digest.call(change, "ZROther") == scope.digest("ZROther")
  abort "#{what} is in the version" unless MonomirScope.new(**tables.call(**change)).rest == scope.rest
end
abort "main# is not in the version" if MonomirScope.new(**tables.call(lines: ["fn main#(): i32 {"])).rest == scope.rest
# The same on modules made at random, whose records name each other in circles: a key changes with exactly the records that
# its text can reach (`names`), whichever name the digests are asked for first.
random = Random.new(1)
circles = 0
60.times do |round|
  names = Array.new(12) { |i| "ZRn#{i}" }
  fields = names.first(10).to_h { |name| [name, { fields: names.sample(random.rand(4), random: random) }] }   # (two have no record)
  made = ->(types) { MonomirScope.new(**tables.call(types: types, statics: [], static_types: {}, drop_plans: {}, forwarders: {}, lines: [])) }
  whole = made.call(fields)
  keys = names.to_h { |name| [name, whole.digest(name)] }
  circles += names.count { |name| fields[name] && fields[name][:fields].any? { |ref| ref != name && whole.names(ref).include?(name) } }
  backwards = made.call(fields)
  abort "the order of the keys matters (round #{round})" unless names.reverse.all? { |name| backwards.digest(name) == keys[name] }
  abort "two names have one key (round #{round})" unless keys.values.uniq.size == names.size
  names.each do |changed|
    other = made.call(fields.merge(changed => { fields: fields.dig(changed, :fields).to_a, size: 1 }))
    names.each do |name|
      next if (other.digest(name) != keys[name]) == whole.names(name).include?(changed)
      abort "round #{round}: the key of #{name} #{whole.names(name).include?(changed) ? "stays" : "changes"} with #{changed}"
    end
  end
end
abort "no circles were tried" unless circles > 100
puts "ok   what a key covers"

# The digests kept for the next build are those that a build with none makes, and are used under the same tables,
# by the same translator and undamaged only.
Dir.mktmpdir do |dir|
  ENV["NFCXX_CACHE"] = dir
  build = lambda do |context, *texts, **change|
    File.write("#{dir}/mir-context", context)
    made = MonomirScope.new(**tables.call(**change))
    made.load("#{dir}/prog.mir")
    fresh = MonomirScope.new(**tables.call(**change))
    computed = 0
    made.define_singleton_method(:texts_digest) { |t| computed += 1; super(t) }
    abort "a kept digest differs" unless [made.rest, *texts.map { |t| made.digest(t) }] == [fresh.rest, *texts.map { |t| fresh.digest(t) }]
    made.save
    computed
  end
  got = [build.call("a", "ZRBox", "ZROther"), build.call("a", "ZRBox", "ZRstatic"), build.call("a", "ZRBox", "ZRstatic"),
         build.call("b", "ZRBox"), build.call("a", "ZRBox", types: base[:types].merge("ZRInner" => { size: 5 }))]
  abort "digests computed: #{got}" unless got == [2, 1, 0, 1, 1]
  Dir["#{dir}/mrustc/scope/*"].each { |file| File.write(file, File.read(file).sub(/.$/) { |c| c == "0" ? "1" : "0" }) }
  abort "a damaged file was used" unless build.call("a", "ZRBox", "ZRstatic") == 2
  ENV.delete("NFCXX_CACHE")
end
puts "ok   digests kept between builds"

programs = Dir["tests/mrustc/{,bench/}*.rs"].sort
# (the longest first, so that no worker is left with one at the end)
queue = programs.sort_by { |p| [-File.size(p), p] }
loads = %w[std scalarize loops inline drops alloc offset vector copies loads bytes asm function-cache].map { |m| "-r./scripts/monomir-#{m}.rb" }
Dir.mktmpdir do |dir|
  failed = []
  reads = traced = 0
  lock = Mutex.new
  [Etc.nprocessors, 4].min.times.map do |n|
    Thread.new do
      while (rs = lock.synchronize { queue.shift })
        work = "#{dir}/#{n}-#{File.basename(rs, ".rs")}"
        Dir.mkdir(work)
        ok = system({ "MRUSTC_TARGET_VER" => "1.90" }, compiler, rs, "-o", "#{work}/p", "-L", std, "--edition", "2021",
                    "-C", "codegen-type=monomir", "-O", out: File::NULL, err: File::NULL)
        next unless ok && File.file?("#{work}/p.mir")   # (a program with a crate of its own, or one that is refused)

        File.write("#{work}/mir-context", "trace")
        env = { "NFCXX_CACHE" => work, "NFCXX_ASM_CACHE" => work, "MRUSTC_MONOMIR_VECTORIZE" => "1" }
        out = IO.popen([env, RbConfig.ruby, *loads, "-r./tests/mrustc/scope-trace.rb", "scripts/monomir-to-pathb.rb",
                        "#{work}/p.mir", "#{work}/p.ir", err: %i[child out]], &:read)
        lock.synchronize do
          traced += 1
          reads += out[/^reads (\d+)$/, 1].to_i
          failed << "#{rs}:\n#{out}" unless out.match?(/\Areads \d+\n\z/)
        end
      end
    end
  end.each(&:join)
  abort failed.join("\n")[0, 6000] unless failed.empty?
  abort "traced #{traced} of #{programs.size} programs" if traced < programs.size / 2
  puts "ok   #{reads} reads of #{traced} programs, all in the keys"
end
