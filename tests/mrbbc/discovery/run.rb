# frozen_string_literal: true
require 'tmpdir'
require 'fileutils'
require 'open3'
require 'json'
require 'rbconfig'
require 'digest'

root = File.expand_path('../../..', __dir__)
runner = File.join(root, 'scripts/world-discover.rb')
def assert(value, message)
  raise message unless value
end
Dir.mktmpdir('world-discovery') do |dir|
  world = File.join(dir, 'world')
  FileUtils.mkdir_p(File.join(world, 'config'))
  File.write(File.join(world, 'Gemfile.lock'), "pinned gems\n")
  File.write(File.join(world, 'dep.rb'), "$discovery_dep = ($discovery_dep || 0) + 1\n")
  File.write(File.join(world, 'again.rb'), "$discovery_again = ($discovery_again || 0) + 1\n")
  File.write(File.join(world, 'auto.rb'), "DiscoveryAuto = 42\n")
  entry = File.join(world, 'config/environment.rb')
  File.write(entry, <<~'SOURCE')
    require_relative '../dep'
    raise 'require repeated' if require_relative '../dep'
    load './again.rb'
    load './again.rb'
    autoload :DiscoveryAuto, File.expand_path('../auto.rb', __dir__)
    raise 'autoload failed' unless DiscoveryAuto == 42
    eval('class Generated; def value; 1; end; end', binding, 'generated-world.rb', 1)
    raise 'counts changed' unless $discovery_dep == 1 && $discovery_again == 2
  SOURCE
  manifest = File.join(dir, 'observed.json')
  run = -> { Open3.capture3(RbConfig.ruby, runner, '--root', 'world', '--output', 'observed.json', '--pin', 'fixture', chdir: dir) }
  _, err, status = run.call
  assert(status.success?, "boot failed: #{err}")
  report = JSON.parse(File.read(manifest))
  assert(report['entry_returned'] && !report['closed_world'] && report['failure'].nil?, 'observation claimed closure or failed')
  paths = report['compilations'].select { |event| event['kind'] == 'file' }.map { |event| event['path'] }
  assert(paths == %w[$WORLD/config/environment.rb $WORLD/dep.rb $WORLD/again.rb $WORLD/again.rb $WORLD/auto.rb], "load order changed: #{paths}")
  generated = report['compilations'].find { |event| event['kind'] == 'eval' }
  assert(generated && generated['source_sha256'], 'eval not fingerprinted')
  assert(generated['source'] == "eval-sources/#{generated['source_sha256']}.rb", 'eval source not content-addressed')
  eval_text = File.binread(File.join(dir, generated['source']))
  assert(Digest::SHA256.hexdigest(eval_text) == generated['source_sha256'], 'eval source does not match its hash')
  assert(eval_text == 'class Generated; def value; 1; end; end', "eval source text changed: #{eval_text.inspect}")
  features = report['loaded_features'].map { |feature| feature['path'] }
  assert(features.include?('$WORLD/dep.rb') && features.include?('$WORLD/auto.rb'), 'resolved require/autoload missing')
  assert(!features.include?('$WORLD/again.rb'), 'load incorrectly treated as require')
  input = report['inputs'].find { |file| file['path'] == '$WORLD/Gemfile.lock' }
  assert(input['sha256'] == Digest::SHA256.file(File.join(world, 'Gemfile.lock')).hexdigest, 'lockfile fingerprint missing')
  assert(report['recorder_features'].any? { |file| file['path'].include?('json') }, 'recorder dependencies not separated')
  # json's own `singleton_class.class_eval` of a string ran before the world's boot: the world uses that json too
  own = report['recorder_compilations'].select { |event| event['receiver'] == '#<Class:JSON>' }
  assert(!own.empty? && own.all? { |event| File.file?(File.join(dir, event['source'])) }, 'the strings the recorder\'s libraries evaluate are not recorded')
  first = report
  _, err, status = run.call
  assert(status.success?, err)
  assert(JSON.parse(File.read(manifest)) == first, 'same world did not produce the same manifest')

  # --probe: what a use of the booted world loads and generates is recorded, and the probe itself is not
  File.write(File.join(world, 'late.rb'), "class Late\n  def attributes = self.class.class_eval(\"def fast = 5\") && fast\nend\n")
  File.write(entry, "autoload :Late, File.expand_path('../late.rb', __dir__)\n")
  File.write(File.join(dir, 'probe.rb'), "eval('1')\nLate.new.attributes == 5 or raise 'probe'\n")
  probed = [RbConfig.ruby, runner, '--root', 'world', '--output', 'observed.json', '--probe', 'probe.rb']
  _, err, status = Open3.capture3(*probed, chdir: dir)
  report = JSON.parse(File.read(manifest))
  assert(status.success? && report['entry_returned'], "probe failed: #{err}")
  events = report['compilations'].map { |event| [event['kind'], event['path'][/[a-z]+\.rb/], event['receiver']] }
  assert(events == [['file', 'environment.rb', nil], ['file', 'late.rb', nil], ['eval', 'late.rb', 'Late']], "the probe's use is not recorded: #{events}")
  _, _, status = run.call
  assert(status.success? && JSON.parse(File.read(manifest))['compilations'].size == 1, 'a boot without a probe uses the world')

  # a string evaluated in a class without a name: what the class finds constants in
  File.write(entry, "module Near; IN = 1; end\nklass = Class.new { include Near; const_set(:OWN, 2) }\nklass.class_eval('def a = IN')\nNear.class_eval('def b = IN')\n")
  _, err, status = run.call
  scopes = JSON.parse(File.read(manifest))['compilations'].select { |event| event['kind'] == 'eval' }.map { |event| event['receiver_scope'] }
  assert(status.success? && scopes.size == 2 && scopes[1].nil? && scopes[0]['constants'] == ['OWN'] && scopes[0]['ancestors'].first(2) == %w[Near Object],
         "the scope of an anonymous class: #{scopes} #{err}")

  File.write(entry, <<~'SOURCE')
    unless ENV['DISCOVERY_FIXTURE_RESTARTED']
      ENV['DISCOVERY_FIXTURE_RESTARTED'] = '1'
      exec RbConfig.ruby, $PROGRAM_NAME
    end
    raise 'discovery arguments leaked' unless ARGV.empty?
    require_relative '../dep'
  SOURCE
  _, err, status = run.call
  report = JSON.parse(File.read(manifest))
  assert(status.success? && report['entry_returned'] && report['pin'] == 'fixture', "reexec lost configuration: #{err}")
  File.write(entry, "require_relative '../missing'\n")
  _, _, status = run.call
  report = JSON.parse(File.read(manifest))
  assert(!status.success? && !report['entry_returned'] && report.dig('failure', 'class') == 'LoadError', 'load failure lost')
  File.write(entry, "raise ArgumentError, 'application error'")
  _, _, status = run.call
  report = JSON.parse(File.read(manifest))
  assert(status.exitstatus == 1 && report.dig('failure', 'class') == 'ArgumentError', 'application error treated as CLI error')
  File.write(entry, 'exit 7')
  _, _, status = run.call
  report = JSON.parse(File.read(manifest))
  assert(status.exitstatus == 7 && report.dig('failure', 'status') == 7 && !report['entry_returned'], 'exit status lost')
  File.write(entry, 'exit 0')
  _, _, status = run.call
  report = JSON.parse(File.read(manifest))
  assert(status.success? && !report['entry_returned'], 'early exit incorrectly marked boot complete')
  File.write(entry, 'class Broken <')
  _, _, status = run.call
  report = JSON.parse(File.read(manifest))
  assert(!status.success? && report.dig('failure', 'class') == 'SyntaxError', 'syntax failure lost')
end
puts 'world-discovery: load order, require-once, autoload, eval, input hashes, reproducibility, reexec and failure checks passed'
