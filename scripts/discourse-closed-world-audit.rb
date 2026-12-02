# frozen_string_literal: true

# Summarizes the closed-world blockers in a Discourse boot manifest (scripts/discourse-discover.sh): where the eval-generated
# code comes from, and which constructs the closed world refuses appear in Discourse's own compiled files.
#
#   ruby scripts/discourse-closed-world-audit.rb build/discourse-discovery/manifest.json
require 'json'

manifest_path, = ARGV
abort 'usage: ruby scripts/discourse-closed-world-audit.rb MANIFEST.json' unless manifest_path

root = File.expand_path('..', __dir__)
manifest = JSON.parse(File.read(manifest_path))
compilations = manifest.fetch('compilations')
files = compilations.select { |e| e['kind'] == 'file' }.map { |e| e['path'] }.uniq
evals = compilations.select { |e| e['kind'] == 'eval' }

puts "compiled files: #{files.size} (#{files.count { |p| p.start_with?('$WORLD/') }} from Discourse)"
puts "eval-generated compilations: #{evals.size} at #{evals.map { |e| [e['caller'], e['line']] }.uniq.size} distinct sites"
puts 'eval sources by gem:'
evals.map { |e| e['caller'].to_s[%r{\$GEM/([^/]+)}, 1] || 'other' }.tally.sort_by { |_, n| -n }.first(12).each do |gem, n|
  puts format('  %6d  %s', n, gem)
end

patterns = {
  'eval' => /\b(?:instance_|class_|module_)?eval\b/,
  'define_method' => /\bdefine_method\b/,
  'method_missing' => /\bmethod_missing\b/,
  'dynamic send' => /\b__send__\(|\bsend\(\s*[^:"'\s]/,
  'binding' => /\bbinding\b/,
  'const_get/const_missing' => /const_get|const_missing/
}
counts = Hash.new(0)
discourse_files = files.select { |p| p.start_with?('$WORLD/') }.map { |p| p.delete_prefix('$WORLD/') }
discourse_files.each do |rel|
  path = File.join(root, 'build/discourse-discovery/source', rel)
  next unless File.file?(path)

  text = File.read(path, encoding: 'UTF-8', invalid: :replace)
  patterns.each { |name, re| counts[name] += text.scan(re).size }
end
puts 'constructs in Discourse-owned compiled files (occurrences):'
patterns.each_key { |name| puts format('  %-24s %d', name, counts[name]) }
