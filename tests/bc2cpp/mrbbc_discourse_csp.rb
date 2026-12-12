#!/usr/bin/env ruby
# Pinned Discourse lib/content_security_policy/default.rb and builder.rb (tests/mrbbc/discourse/upstream, checked against
# manifest.json), compiled whole through mrbbc: every method runs unchanged. The CRuby reference loads the same two files
# through their own require lines, with a stub for the parent file lib/content_security_policy.rb (it only requires these
# two and the extension file). The native program is the two files' source concatenated with the require lines removed,
# the only change. tests/mrbbc/discourse/csp_fixtures.rb stands in for Rails, ActiveSupport and Discourse, and
# tests/mrbbc/discourse/csp_entry.rb runs the scenarios below. Each case runs in three value layouts with default and stress
# GC and must match CRuby byte for byte.
require 'digest'
require 'json'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
fixtures = File.join(root, 'tests/mrbbc/discourse')
upstream = File.join(fixtures, 'upstream')
manifest = JSON.parse(File.read(File.join(upstream, 'manifest.json')))
raise 'Discourse fixture pin is stale' unless manifest.fetch('pin') == File.read(File.join(root, 'worlds/discourse/PIN')).strip
names = %w[content_security_policy/default.rb content_security_policy/builder.rb]
names.each do |name|
  path = File.join(upstream, name)
  raise "#{name} snapshot changed" unless Digest::SHA256.file(path).hexdigest == manifest.fetch('files').fetch(name)
  if ENV['DISCOURSE_CHECKOUT']
    actual = File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib', name)
    raise "upstream differs: #{name}" unless File.binread(actual) == File.binread(path)
  end
end
fixture = File.join(fixtures, 'csp_fixtures.rb')
entry = File.join(fixtures, 'csp_entry.rb')

# The scenario, then key=value settings; ext= gives one extension (its spec is parsed by csp_entry.rb).
cases = []
[
  ['default'],
  ['default', 'https=1'],
  ['default', 'https=1', 'report_only=1'],
  ['default', 'report_only=1'],
  ['default', 'report_uri=https://csp.example/report'],
  ['default', 'report_uri= '],
  ['default', 'https=1', 'report_uri=https://csp.example/r', 'frame=1', 'hosts=x.example', 'report_only=1'],
  ['default', 'frame=1', 'hosts=a.example.com,b.example.com'],
  ['default', 'frame=1', 'embed_any=1', 'hosts=a.example.com'],
  ['default', 'frame=0', 'hosts=a.example.com'],
  ['default', 'cdn=https://cdn.example', 'base=/forum'],
  ['default', 'cdn=https://cdn.example', 'base=~'],
  ['default', 's3=1', 's3_cdn=https://s3.example', 's3_asset=https://assets.example', 'base=/forum'],
  ['default', 's3=1', 's3_cdn=https://s3.example'],
  ['default', 's3=1', 'cdn=https://cdn.example', 'base=/forum'],
  ['default', 's3=1', 's3_cdn= ', 'cdn=~'],
  ['policy', 'base_url=https://forum.example', "ext=script-src:'unsafe-inline','self',/assets/app.js,'nonce-abc'"],
  ['policy', 'base_url=https://forum.example', 'ext=base-uri:/x,https://other.example'],
  ['policy', 'base_url=https://forum.example', 'ext=object-src:https://o.example'],
  ['policy', 'base_url=https://forum.example', 'ext=frame-ancestors:a b.example,ok.example'],
  ['policy', 'base_url=https://forum.example', 'ext=frame-ancestors:x;y,ok.example'],
  ['policy', 'base_url=https://forum.example', 'ext=connect-src:https://api.example'],
  ['policy', 'base_url=https://forum.example', "ext=Script_Src:'strict-dynamic'"],
  ['policy', 'base_url=https://forum.example', "ext=script_src:'strict-dynamic','wasm-unsafe-eval'"],
  ['policy', 'base_url=https://forum.example', 'ext=manifest-src!:/m.json'],
  ['policy', 'base_url=https://forum.example', 'ext=bogus'],
  ['policy', 'base_url=https://forum.example', "ext=manifest-src:'self'", "ext=script-src:'nonce-1'"],
  ['policy', 'base_url=https://forum.example', 'https=1', 'report_uri=https://csp.example/r', 'frame=1',
   'hosts=h.example', 'ext=worker-src:/w.js'],
  ['policy', 'base_url=https://forum.example', 'report_only=1', 'https=1'],
  ['policy', 'base_url=https://forum.example', 'cdn=https://cdn.example', 'base=/forum', 'ext=frame-ancestors:/f.html'],
  ['policy', 'base_url=https://forum.example', 's3=1', 's3_cdn=https://s3.example', "ext=script-src:'nonce-2'"],
].each { |args| cases << args }

checks = 0
Dir.mktmpdir('mrbbc-discourse-csp') do |dir|
  # The parent file is not under test: its only job in the reference is to satisfy the two requires' lookup.
  File.write(File.join(dir, 'content_security_policy.rb'), "# parent file: not under test\n")
  reference = File.join(dir, 'csp-reference.rb')
  File.write(reference, "$LOAD_PATH.unshift(#{upstream.dump}, #{dir.dump})\n" + File.read(fixture) +
                        "require 'content_security_policy/builder'\n" + File.read(entry))
  expected = cases.map do |args|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, reference, *args)
    raise "reference failed for #{args.inspect}: #{err}" unless status.success? && err.empty?
    out.b
  end

  # The native source: the pinned files' bodies in require order, with exactly their two require lines removed.
  bodies = names.map do |name|
    source = File.read(File.join(upstream, name))
    stripped = source.gsub(/^require ['"][^'"]+['"]\n/, '')
    raise "#{name} has an unexpected require count" unless source.scan(/^require /).size == 1
    stripped
  end
  program = File.join(dir, 'csp-native.rb')
  File.write(program, File.read(fixture) + bodies.join("\n") + "\n" + File.read(entry))
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program], output: File.join(dir, "csp-#{value}"), return_status: true,
                                      value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |args, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        raise "#{args.inspect} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}\n--- CRuby\n#{expected[index]}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse content security policy (default.rb, builder.rb): #{cases.size} cases, #{checks} differential checks passed " \
     '(2 whole files, 3 layouts, default/stress GC)'
