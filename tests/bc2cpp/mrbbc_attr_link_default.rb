#!/usr/bin/env ruby
# frozen_string_literal: true

# ATTR_LINK by default (docs/notes/mrbbc-pathb.md): a bc2cpp build of Ruby sources with model files (under an app/models
# directory) below a db/schema.rb or db/structure.sql passes the lowerer the link scripts/mrbbc-attr-link.rb writes from them.
# The program is tests/mrbbc/attr_link_app: two models and a plugin's, with a model whose own def and a later redefinition
# make the prediction wrong. Checked: the lowering predicts calls with the schema and none without it, with
# BC2CPP_MRBBC_NO_ATTR_LINK=1 or with a link that names no class; and the native program prints what CRuby does either way.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_attr_link_default.rb
require 'fileutils'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
app = File.join(root, 'tests/mrbbc/attr_link_app')
names = %w[support.rb app/models/post.rb app/models/draft.rb plugins/extra/app/models/extra_note.rb main.rb]

# the number of calls the lowering predicted from a link, or nil when it was given none (--compact, as a large program is
# lowered: there each self call is a lookup the prediction can check)
def predicted(sources, dir, env = {})
  lower = ScriptWorldMrbbcBuild.ensure_lower
  clear = { 'BC2CPP_MRBBC_ATTR_LINK' => nil, 'BC2CPP_MRBBC_NO_ATTR_LINK' => nil }
  env = clear.merge('BC2CPP_NO_MRBC' => '1', 'OUT_DIR' => dir, 'OUT_SYMBOL' => 'program', 'BC2CPP_MRBBC_LOWER' => lower).merge(env)
  ruby_env, ruby = ScriptWorldMrbbcBuild.ruby
  _ir, err, st = Open3.capture3(ruby_env.merge(env), *ruby, File.join(ScriptWorldMrbbcBuild::ROOT, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'),
                                '--mrbbc-value=8', '--mrbbc-compact', *sources)
  raise "lowering: #{err}" unless st.success?

  err[/^attr_link: (\d+) of them predicted from the attribute link$/, 1]&.to_i
end

checks = 0
check = lambda do |what, got, want|
  raise "#{what}: #{got.inspect}, expected #{want.inspect}" unless got == want

  checks += 1
end
Dir.mktmpdir('mrbbc-attr-link') do |dir|
  sources = names.map { |name| File.join(app, name) }
  expected, err, st = Open3.capture3(RbConfig.ruby, '-e', 'ARGV.each { |file| load file }', *sources)
  raise "reference: #{err}" unless st.success?

  # (the calls of Post's columns and of Draft's id and rank; Draft's title is its own def)
  check.call('with the schema', predicted(sources, dir), 8)
  # the link the build wrote: the plugin's model has the application's schema
  check.call('the link', File.readlines(File.join(dir, 'attr.link'), chomp: true).grep(/\Aclass /),
             ['class Draft id title rank', 'class ExtraNote title', 'class Post id title body rank'])
  check.call('BC2CPP_MRBBC_NO_ATTR_LINK=1', predicted(sources, dir, 'BC2CPP_MRBBC_NO_ATTR_LINK' => '1'), nil)
  empty = File.join(dir, 'empty.link')
  File.write(empty, "reader _read_attribute\nwriter _write_attribute\n")
  check.call('BC2CPP_MRBBC_ATTR_LINK of no class', predicted(sources, dir, 'BC2CPP_MRBBC_ATTR_LINK' => empty), nil)
  # mrbc_rb's parts of a file (FILE#D, FILE#L<first>-<last>) are model files too
  list = File.join(dir, 'parts.txt')
  File.write(list, "#{File.join(app, 'app/models/post.rb')}#D\n#{File.join(app, 'app/models/draft.rb')}#L1-5\n")
  parts = File.join(dir, 'parts.link')
  system(RbConfig.ruby, File.join(root, 'scripts/mrbbc-attr-link.rb'), "--sources=#{list}", '-o', parts, exception: true)
  check.call('parts of files', File.readlines(parts, chomp: true).grep(/\Aclass /), ['class Draft id title rank', 'class Post id title body rank'])
  # the same program with no schema above its models
  bare = File.join(dir, 'bare')
  copies = names.map do |name|
    File.join(bare, name).tap do |copy|
      FileUtils.mkdir_p(File.dirname(copy))
      FileUtils.cp(File.join(app, name), copy)
    end
  end
  check.call('without a schema', predicted(copies, dir), nil)
  # a structure.sql is read too, and before a schema.rb
  sql = File.join(dir, 'sql')
  FileUtils.cp_r(bare, sql)
  FileUtils.mkdir_p(File.join(sql, 'db'))
  FileUtils.cp(File.join(app, 'db/schema.rb'), File.join(sql, 'db/schema.rb'))
  File.write(File.join(sql, 'db/structure.sql'), "CREATE TABLE public.posts (\n    id bigint NOT NULL,\n    title character varying\n);\n")
  check.call('with a structure.sql', predicted(names.map { |name| File.join(sql, name) }, dir), 4)

  [{}, { 'BC2CPP_MRBBC_NO_ATTR_LINK' => '1' }].each do |env|
    env.each { |key, value| ENV[key] = value }
    exe = ScriptWorldMrbbcBuild.build(sources: sources, output: File.join(dir, "app-#{env.size}"))
    [nil, '1'].each do |threshold|
      out, err, st = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "program #{env} GC=#{threshold.inspect}:\n#{out}#{err}\nwant:\n#{expected}" unless st.success? && err.empty? && out == expected

      checks += 1
    end
  ensure
    env.each_key { |key| ENV.delete(key) }
  end
end
puts "attr link default: #{checks} checks passed"
