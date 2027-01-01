#!/usr/bin/env ruby
# frozen_string_literal: true

# mrbbc-attr-link.rb --schema=db/structure.sql --models=DIR [--models=DIR ...] [-o LINK]
# mrbbc-attr-link.rb --sources=LIST -o LINK
#
# Writes the file mrbbc_lower's --attr-link reads (ATTR_LINK, docs/notes/mrbbc-pathb.md): for each model class under the
# directories, the columns of its table in the schema. Rails compiles each attribute method once into a shared module and gives
# it to every model that has the column; the link lets a self call of a column's name in the model's own code be predicted as
# that shared method. The prediction is checked against the lookup at each call, so a wrong line here costs time and no more.
#
# --sources (what a bc2cpp build of Ruby sources runs by itself, see docs/notes/mrbbc-pathb.md): LIST names the program's sources,
# one a line; the model files among them (under an app/models directory) are linked against the schema above each, and no file
# is written when there is none.
#
# The schema is a structure.sql (`CREATE TABLE name (` with one column a line) or a schema.rb. A model is a class with a superclass in a file
# of a models directory whose name is the file's (app/models/topic_user.rb: TopicUser, with the modules it is written in); its
# table is the one `self.table_name = "..."` names, else the plural of the path under the directory (admin/user: admin_users),
# else that of the file's name. A class with no such table (one that shares its parent's, an abstract one) is left out.
require 'optparse'

module MrbbcAttrLink
  SCHEMAS = %w[db/structure.sql db/schema.rb].freeze

  # { table => columns } of a structure.sql (`CREATE TABLE name (` with one column a line) or a schema.rb (`create_table "name"`
  # with one `t.type "column"` a line, and the `id` it adds unless `id: false`; `primary_key: "name"` names it)
  def self.tables(schema)
    tables = {}
    columns = nil
    ruby = File.extname(schema) == '.rb'
    File.foreach(schema) do |line|
      if ruby
        if (m = line.match(/\A\s*create_table "(\w+)"(.*)/))
          columns = tables[m[1]] = []
          columns << (m[2][/primary_key: "(\w+)"/, 1] || 'id') unless m[2].match?(/\bid: false\b/)
        elsif line.match?(/\A\s*end\b/)
          columns = nil
        elsif columns && (m = line.match(/\A\s*t\.(\w+)\s+"(\w+)"/)) && !m[1].end_with?('index', 'constraint', 'foreign_key')
          columns << m[2]
        end
      elsif (m = line.match(/\ACREATE (?:UNLOGGED )?TABLE (?:IF NOT EXISTS )?(?:\w+\.)?"?(\w+)"? \(/))
        columns = tables[m[1]] = []
      elsif line.start_with?(');')
        columns = nil
      elsif columns && (m = line.match(/\A\s+"?(\w+)"? /)) && !%w[CONSTRAINT PRIMARY UNIQUE FOREIGN CHECK EXCLUDE].include?(m[1])
        columns << m[1]
      end
    end
    tables
  end

  def self.underscore(name) = name.gsub(/([A-Z]+)([A-Z][a-z])/, '\1_\2').gsub(/([a-z\d])([A-Z])/, '\1_\2').downcase

  def self.plural(word)
    return "#{word[0..-2]}ies" if word.end_with?('y') && !word.end_with?('ay', 'ey', 'oy', 'uy')
    return "#{word}es" if word.end_with?('s', 'x', 'ch', 'sh')

    "#{word}s"
  end

  # the full name of the class of the file's name, with its node, or nil
  def self.model_class(node, base, scope = [])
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

  # { class => columns } of the model files (each with its models directory) against a schema's tables
  def self.classes(tables, files)
    require 'prism' # (here: a caller may load this file before Bundler chooses its Prism)
    lines = {}
    files.each do |dir, file|
      rel = file.delete_prefix("#{dir}/").delete_suffix('.rb').delete_prefix('concerns/')
      name, node = model_class(Prism.parse_file(file).value, File.basename(rel))
      next unless name

      explicit = node.slice[/self\.table_name\s*=\s*["'](\w+)["']/, 1]
      table = [explicit, plural(rel.tr('/', '_')), plural(File.basename(rel))].compact.find { |t| tables.key?(t) }
      lines[name] ||= tables[table] if table
    end
    lines
  end

  def self.text(lines)
    text = +"# scripts/mrbbc-attr-link.rb: each model class and the columns of its table (mrbbc_lower --attr-link)\n"
    text << "reader _read_attribute\nwriter _write_attribute\n"
    lines.sort.each { |name, cols| text << "class #{name} #{cols.join(' ')}\n" }
    text
  end

  # The schema of each model file among a program's sources: { schema => [[models directory, file]] }. A model file is one
  # under an app/models directory; its schema is the db/structure.sql, else db/schema.rb, of the nearest directory above that
  # has one (a plugin's models use the application's). Files with no schema above them are left out. A source may be one of
  # mrbc_rb's parts of a file (FILE#D, FILE#L<first>-<last>).
  def self.detect(sources)
    found = {}
    schemas = {}
    sources.each do |source|
      source = source.sub(/#(?:D|L\d+-\d+)\z/, '') # (mrbc_rb's FILE#D and FILE#L<first>-<last> inputs)
      at = source.rindex('/app/models/')
      next unless at && source.end_with?('.rb')

      root = File.expand_path(source[0...at])
      schema = schemas.fetch(root) do
        dir = root
        hit = nil
        loop do
          hit = SCHEMAS.map { |name| File.join(dir, name) }.find { |path| File.file?(path) }
          parent = File.dirname(dir)
          break if hit || parent == dir

          dir = parent
        end
        schemas[root] = hit
      end
      (found[schema] ||= []) << [File.join(root, 'app/models'), File.expand_path(source)] if schema
    end
    found
  end
end

if $PROGRAM_NAME == __FILE__
  schema = nil
  dirs = []
  out = nil
  sources = nil
  OptionParser.new do |o|
    o.on('--schema=FILE') { |v| schema = v }
    o.on('--models=DIR') { |v| dirs << v }
    o.on('--sources=FILE') { |v| sources = v }
    o.on('-o FILE') { |v| out = v }
  end.parse!
  lines = {}
  tables = 0
  if sources
    # (what a bc2cpp build runs: the first schema to name a class keeps it)
    MrbbcAttrLink.detect(File.readlines(sources, chomp: true)).each do |found, files|
      of = MrbbcAttrLink.tables(found)
      tables += of.size
      lines = MrbbcAttrLink.classes(of, files).merge(lines)
    end
    exit 0 if lines.empty? # no file: nothing to link
  else
    abort 'usage: mrbbc-attr-link.rb --schema=SCHEMA --models=DIR [--models=DIR ...] [-o LINK] | --sources=LIST -o LINK' if schema.nil? || dirs.empty?
    of = MrbbcAttrLink.tables(schema)
    tables = of.size
    lines = MrbbcAttrLink.classes(of, dirs.flat_map { |dir| Dir[File.join(dir, '**/*.rb')].sort.map { |file| [dir, file] } })
  end
  text = MrbbcAttrLink.text(lines)
  out ? File.write(out, text) : $stdout.write(text)
  warn "attr link: #{lines.size} classes of #{tables} tables" unless sources
end
