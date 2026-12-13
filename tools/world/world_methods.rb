# frozen_string_literal: true

# world_methods.rb MANIFEST [OUTPUT]
#
# Writes the method table of a discovery manifest (tools/world/discover.rb) as the text mrbbc_lower --world-methods reads:
#   M <owner> <singleton 0|1> <name>   a method the world defines (its owner is a named class or module)
#   A <owner> <ancestor>               an instance ancestor of the owner, the owner itself first
#   S <owner> <ancestor>               a singleton ancestor of the owner (its superclasses' singleton classes, extended modules)
# Tab separated. Anonymous owners are left out: their names are digests, not names a send can reach.
require 'json'

manifest = JSON.parse(File.read(ARGV.fetch(0)))
output = ARGV[1] ? File.open(ARGV[1], 'w') : $stdout
anonymous = ->(name) { name.nil? || name.start_with?('#<') }
manifest.fetch('methods').each do |row|
  next if anonymous.call(row['owner'])
  output.puts ['M', row['owner'], row['singleton'] ? 1 : 0, row['name']].join("\t")
end
manifest.fetch('owner_ancestors').each do |row|
  row.fetch('ancestors').each { |ancestor| output.puts ['A', row['owner'], ancestor].join("\t") }
  row.fetch('singleton_ancestors', []).each { |ancestor| output.puts ['S', row['owner'], ancestor].join("\t") }
end
output.close if ARGV[1]
