#!/usr/bin/env ruby
# frozen_string_literal: true

# mrbbc-attr-link.rb --schema=db/structure.sql --models=DIR [--models=DIR ...] [-o LINK]
#
# Writes the file mrbbc_lower's --attr-link reads (ATTR_LINK, docs/notes/mrbbc-pathb.md): for each model class under the
# directories, the columns of its table in the schema. Rails compiles each attribute method once into a shared module and gives
# it to every model that has the column; the link lets a self call of a column's name in the model's own code be predicted as
# that shared method. The prediction is checked against the lookup at each call, so a wrong line here costs time and no more.
#
# The schema is a structure.sql (`CREATE TABLE name (` with one column a line). A model is a class with a superclass in a file
# of a models directory whose name is the file's (app/models/topic_user.rb: TopicUser, with the modules it is written in); its
# table is the one `self.table_name = "..."` names, else the plural of the path under the directory (admin/user: admin_users),
# else that of the file's name. A class with no such table (one that shares its parent's, an abstract one) is left out.
require 'optparse'
require 'prism'

schema = nil
dirs = []
out = nil
OptionParser.new do |o|
  o.on('--schema=FILE') { |v| schema = v }
  o.on('--models=DIR') { |v| dirs << v }
  o.on('-o FILE') { |v| out = v }
end.parse!
abort 'usage: mrbbc-attr-link.rb --schema=db/structure.sql --models=DIR [--models=DIR ...] [-o LINK]' if schema.nil? || dirs.empty?

tables = {}
columns = nil
File.foreach(schema) do |line|
  if (m = line.match(/\ACREATE (?:UNLOGGED )?TABLE (?:IF NOT EXISTS )?(?:\w+\.)?"?(\w+)"? \(/))
    columns = tables[m[1]] = []
  elsif line.start_with?(');')
    columns = nil
  elsif columns && (m = line.match(/\A\s+"?(\w+)"? /)) && !%w[CONSTRAINT PRIMARY UNIQUE FOREIGN CHECK EXCLUDE].include?(m[1])
    columns << m[1]
  end
end

def underscore(name) = name.gsub(/([A-Z]+)([A-Z][a-z])/, '\1_\2').gsub(/([a-z\d])([A-Z])/, '\1_\2').downcase

def plural(word)
  return "#{word[0..-2]}ies" if word.end_with?('y') && !word.end_with?('ay', 'ey', 'oy', 'uy')
  return "#{word}es" if word.end_with?('s', 'x', 'ch', 'sh')

  "#{word}s"
end

# the full name of the class of the file's name, with its node, or nil
def model_class(node, base, scope = [])
  case node
  when Prism::ModuleNode, Prism::ClassNode
    name = scope + node.constant_path.slice.delete_prefix('::').split('::')
    return [name.join('::'), node] if node.is_a?(Prism::ClassNode) && node.superclass && underscore(name.last) == base

    scope = name
  end
  node.compact_child_nodes.each do |child|
    found = model_class(child, base, scope)
    return found if found
  end
  nil
end

lines = {}
dirs.each do |dir|
  Dir[File.join(dir, '**/*.rb')].sort.each do |file|
    rel = file.delete_prefix("#{dir}/").delete_suffix('.rb').delete_prefix('concerns/')
    name, node = model_class(Prism.parse_file(file).value, File.basename(rel))
    next unless name

    explicit = node.slice[/self\.table_name\s*=\s*["'](\w+)["']/, 1]
    table = [explicit, plural(rel.tr('/', '_')), plural(File.basename(rel))].compact.find { |t| tables.key?(t) }
    lines[name] ||= tables[table] if table
  end
end
text = +"# scripts/mrbbc-attr-link.rb: each model class and the columns of its table (mrbbc_lower --attr-link)\n"
text << "reader _read_attribute\nwriter _write_attribute\n"
lines.sort.each { |name, cols| text << "class #{name} #{cols.join(' ')}\n" }
out ? File.write(out, text) : $stdout.write(text)
warn "attr link: #{lines.size} classes of #{tables.size} tables"
