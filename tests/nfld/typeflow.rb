# frozen_string_literal: true
# The compiled nfld is built with mrbbc's type flow (scripts/nfcxx-mrbbc.rb: type_flow). A change that turns it off says
# nothing in a build, so it is asked here: of nfld itself, and of small programs that keep and that break what it assumes.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../scripts/nfcxx-mrbbc'

root = File.expand_path('../..', __dir__)
# the lowering of SOURCES as the build asks for it, with the flow's count of rounds (on) or its reason (off)
lowering = lambda do |sources, table, scope, flags: [], threads: false|
  code = <<~RUBY
    require 'tmpdir'
    require ARGV.shift
    scope, table, flags, threads = ARGV.shift(4)
    Dir.mktmpdir do |dir|
      ScriptWorldMrbbcBuild.lower_ir(sources: ARGV, dir: dir, module_natives: table, type_flow_in: scope, flags: flags.split,
                                     threads: threads == 'threads')
    end
  RUBY
  _, err, status = Open3.capture3({ 'MRBBC_FLOW_STATS' => '1' }, RbConfig.ruby, '-e', code,
                                  File.join(root, 'bc2cpp/tools/script_world/mrbbc_build'), scope, table, flags.join(' '),
                                  threads ? 'threads' : '', *sources)
  abort "typeflow: the lowering failed:\n#{err}" unless status.success?
  err[/^type_flow: (off \(.*\)|\d+ rounds)/, 1].to_s.sub(/\A\d+ rounds\z/, 'on')
end

failed = 0
says = lambda do |what, want, got|
  next if got == want

  failed += 1
  puts "FAIL #{what}: type flow is #{got.inspect}, #{want.inspect} expected"
end

helper = NfcxxMrbbc::BUILDS.fetch('nfld')
table = File.join(root, "#{helper.natives}.natives")
# (as the build lowers it: scripts/nfcxx-mrbbc.rb's threads)
says.call('nfld', 'on', lowering.call(helper.build.map { |path| File.join(root, path) }, table, helper.type_flow, threads: helper.threads))

Dir.mktmpdir do |dir|
  program = File.join(dir, 'program.rb')
  natives = File.join(dir, 'program.natives')
  File.write(natives, "C twice c_twice 1\n")
  source = "module K\n  class Box\n    def initialize(v) = @v = v\n    def v = @v\n  end\nend\np C.twice(K::Box.new(2).v)\n"
  File.write(program, source)
  says.call('a module native', 'on', lowering.call([program], natives, 'K'))
  says.call('a native of unknown calls', 'off (natives of unknown calls)',
            lowering.call([program], natives, 'K', flags: ['--mrbbc-native=other']))
  File.write(program, "#{source}p K::Box.new(1).send(ARGV[0].to_sym)\n")
  # (COMPUTED_SEND_GUARD: the flow stays on, and the runtime refuses the names its facts depend on; tests/mrbbc/lower/run.sh checks --no-send-guard)
  says.call('a computed send', 'on', lowering.call([program], natives, 'K'))
  File.write(program, "#{source}K::Box.define_method(ARGV[0].to_sym) { 1 }\n")
  says.call('a method defined by a computed name', 'off (a rebinding of methods)', lowering.call([program], natives, 'K'))
end
abort "typeflow: #{failed} failed" unless failed.zero?
puts 'typeflow: 5 passed'
