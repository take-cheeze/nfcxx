#!/usr/bin/env ruby
# frozen_string_literal: true
# The records of a dump as the translator cuts them out with substring searches (MonomirCut, scripts/monomir-to-pathb.rb): what the
# patterns that they stand for find, in made-up texts and in the dumps of the test programs.
require "tmpdir"
require "etc"

Dir.chdir(File.expand_path("../..", __dir__))
$monomir_preload_only = true
load "./scripts/monomir-to-pathb.rb"
PATTERNS = [MONOMIR_RE_TYPE, MONOMIR_RE_FN_BODY, MONOMIR_RE_FN_TYPED].freeze
check = lambda do |text, what|
  PATTERNS.each do |re|
    got = MonomirCut.scan(text, re)
    want = text.scan(re)
    abort "#{what}: #{re.inspect} gives #{got.inspect[0, 300]}, not #{want.inspect[0, 300]}\nof #{text[0, 600].inspect}" unless got == want
  end
end

["", "type ", "fn ", "type A {\n}", "type A {\n}\ntype B {\n\tx\n}", "fn f(): u8 {\n}\nfn g() {\n\tx\n}\n", "fn f()\n {\n\tx\n}", "x type A {\n\ty\n}",
 "fn f(a) : u8 {\n\n}\nfn g(): u8{\n\tx\n}\nfn {\n\tx\n}\n", "type A {\n\té\n}\nfn f(é): u8 {\n\tx\n}"].each { |text| check.call(text, "a text") }
random = Random.new(1)
pieces = ["type ", "fn ", "A", " {\n", "{\n", "\n}", "\n", "}", " ", "\t", "(a, b)", ": u8", " = \"c\";", "x;", "type A {\n\tSIZE 1, ALIGN 1;\n}\n",
          "fn f(u8): () {\n\tlet a: u8;\n}\n", "fn g(u8): () = \"g\":\"C\";\n"]
found = 0
20_000.times do |n|
  text = Array.new(random.rand(1..14)) { pieces.sample(random: random) }.join
  check.call(text, "text #{n}")
  found += PATTERNS.sum { |re| text.scan(re).size }
end
abort "the texts have #{found} records" unless found > 10_000
puts "ok   #{found} records of made-up texts"

compiler = ENV.fetch("MRUSTC", "build/mrustc/src/bin/mrustc")
std = ENV.fetch("MRUSTC_STD", "build/mrustc/src/output-1.90.0")
programs = Dir["tests/mrustc/{,bench/}*.rs"].sort
queue = programs.dup
lock = Mutex.new
dumps = found = 0
Dir.mktmpdir do |dir|
  [Etc.nprocessors, 4].min.times.map do |n|
    Thread.new do
      while (rs = lock.synchronize { queue.shift })
        out = "#{dir}/#{n}-#{File.basename(rs, ".rs")}"
        ok = system({ "MRUSTC_TARGET_VER" => "1.90" }, compiler, rs, "-o", out, "-L", std, "--edition", "2021",
                    "-C", "codegen-type=monomir", "-O", out: File::NULL, err: File::NULL)
        next unless ok && File.file?("#{out}.mir")   # (a program with a crate of its own, or one that is refused)

        text = File.read("#{out}.mir")
        lock.synchronize do
          check.call(text, rs)
          dumps += 1
          found += MonomirCut.scan(text, MONOMIR_RE_FN_TYPED).size
        end
      end
    end
  end.each(&:join)
end
abort "read #{dumps} of #{programs.size} dumps" if dumps < programs.size / 2
puts "ok   #{found} functions of #{dumps} dumps"
