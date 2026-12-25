#!/usr/bin/env ruby
# frozen_string_literal: true

# mrbbc-eval-units.rb discover [--interp] PROGRAM.rb|SOURCES.txt [-o UNITS.json] [-- ARGS...]
# mrbbc-eval-units.rb manifest MANIFEST.json [-o UNITS.json]
# mrbbc-eval-units.rb generate UNITS.json [-o units.rb]
#
# Prototype of class-scope string eval in a closed world (docs/notes/discourse-closed-world-audit.md, "String eval"). A closed
# program compiles no code at run time, but the strings its boot gives class_eval and module_eval are fixed templates.
#   discover  runs PROGRAM under CRuby with a hook on Module#class_eval and module_eval of a String, and writes each
#             (class name, source) the run evaluated, once, in order: [{"class": "Model", "code": "def a; end"}, ...].
#   generate  writes Ruby source that defines MRBBC_EVAL_UNITS, a Hash of "Class\0source" to a lambda running the source as a
#             class block of that class (`Model.class_eval { ... }`). Compile it before PROGRAM (the units are lambdas, so
#             the classes need not exist yet): the lowering sees the defs in the units as the program's own, and the runtime's
#             class_eval(String) looks the pair up (mrbbc_eval_string) instead of raising NotImplementedError.
#   manifest  takes the strings from a recorded boot instead (scripts/world-discover.rb's manifest.json, which has each string
#             and its class), with their constants and class variables spelled out (scripts/eval_unit_scope.rb). It leaves out,
#             and counts on stderr, one that defines a constant or a class: those calls still raise NotImplementedError. A string
#             of an anonymous class is keyed by its source alone ("#<anon>"): its unit takes the class.
#   discover --interp  needs no CRuby: it runs PROGRAM in nfcast-rb (the interpreter of the build) whose runtime, with
#             MRBBC_EVAL_RECORD set, writes each string without a unit to a file and answers nil instead of raising, so the run
#             goes on. A string only reached once an earlier one defined a method is found by iterating to a fixed point: build
#             the units of the strings so far, lower them with the program, run it, and repeat until a run records nothing new.
#             It also finds instance_eval of a class (its units run as `Cls.instance_eval { }`: class methods) and the
#             strings of an anonymous class (Class.new, Struct.new, Module.new), keyed by the order the classes were made in.
# PROGRAM may be a SOURCES LIST (a `.txt`: one path a line, the entry last; scripts/mrbbc-gem-sources.rb writes one, with the
# closed world prelude, tests/mrbbc/runtime/closed_world_prelude.rb, first). --interp compiles every file of it (units first),
# as the build does; the CRuby discovery runs the entry only, as CRuby's own core needs no prelude (and the prelude's no-op
# `autoload` would break CRuby's loading).
# A source that is not a self-contained body (it reads the caller's locals, or needs its file and line) is not a unit: discover
# keeps it, and the lowering or the run reports it. An anonymous class has no name to put before the block: the CRuby
# discovery skips it, and --interp gives it the key "#<anon:N>" (N-th anonymous class made) with a unit that takes the class.
require 'digest'
require 'fileutils'
require 'json'
require 'open3'
require 'rbconfig'
require 'tmpdir'

HOOK = <<~'RUBY'
  require 'json'
  module MrbbcEvalRecorder
    UNITS = []
    def self.record(mod, code, kind = 'class_eval')
      name = mod.name
      return if name.nil? || UNITS.any? { |u| u['class'] == name && u['code'] == code && u['kind'] == kind }

      UNITS << { 'kind' => kind, 'class' => name, 'anon' => 0, 'code' => code }
    end

    def class_eval(*args, &block)
      MrbbcEvalRecorder.record(self, args[0]) if args[0].is_a?(String) && !block
      super
    end
    alias module_eval class_eval

    def instance_eval(*args, &block)
      MrbbcEvalRecorder.record(self, args[0], 'instance_eval') if args[0].is_a?(String) && !block
      super
    end
  end
  Module.prepend(MrbbcEvalRecorder)
  at_exit { File.write(ENV.fetch('MRBBC_EVAL_UNITS_OUT'), JSON.pretty_generate(MrbbcEvalRecorder::UNITS)) }
RUBY

# [files to compile in order, the entry]: PROGRAM is a .rb file, or a sources list (.txt) whose last line is the entry
def program_sources(program)
  program = File.expand_path(program)
  return [[program], program] unless File.extname(program) == '.txt'

  files = File.readlines(program, chomp: true).reject { |l| l.strip.empty? || l.start_with?('#') }
                .map { |l| File.expand_path(l, File.dirname(program)) }
  abort "#{program}: an empty sources list" if files.empty?
  [files, files.last]
end

def discover(program, out, args)
  program = program_sources(program).last
  Dir.mktmpdir('mrbbc-eval-units') do |dir|
    hook = File.join(dir, 'hook.rb')
    File.write(hook, HOOK)
    stdout, stderr, status = Open3.capture3({ 'MRBBC_EVAL_UNITS_OUT' => out }, RbConfig.ruby, '-r', hook, program, *args)
    $stderr.write(stderr)
    abort "discover: #{program} failed (#{status.exitstatus})" unless status.success?
    stdout
  end
end

# A source that reads a local variable of the method that evaluated it has no such variable in a unit. One idiom is known: Faraday's
# Options.memoized(key), whose `key` is the name the source goes on to define. With any other the read raises NameError when
# the unit runs.
CALLER_LOCAL = /\A(\s*)remove_method\((\w+)\) if method_defined\?\(\2, false\)\n(\s*def (\w+)\()/
def without_caller_locals(source)
  source.sub(CALLER_LOCAL) { "#{$1}remove_method(:#{$4}) if method_defined?(:#{$4}, false)\n#{$3}" }
end

# The body of a unit whose string defines modules in an anonymous one: a block cannot open the module it gets, so each copy the boot
# made is a module of its own (MRBBC_ANON<N>, one per receiver), taken in the boot's order, and its constants are set on the receiver.
def anonymous_copies(unit)
  copies = unit['homes'].map.with_index(1) do |home, i|
    sets = unit['names'].map { |n| "    k.const_set(:#{n}, MRBBC_ANON#{home}::#{n}) unless k.const_defined?(:#{n}, false)\n" }.join
    "  when #{i}\n    module MRBBC_ANON#{home}\n#{unit['body']}\n    end\n#{sets}"
  end
  id = Digest::SHA256.hexdigest(unit['code'])[0, 12].dump
  "  case (MRBBC_ANON_RUNS[#{id}] = (MRBBC_ANON_RUNS[#{id}] || 0) + 1)\n#{copies.join}  else raise NotImplementedError, " \
    "\"more copies of an evaluated module than the recorded boot made\"\n  end\n  nil\n"
end

# Units a file's top level cannot hold in one literal: each block of UNIT_CHUNK assignments is a function of its own
UNIT_CHUNK = 100

def generate(units)
  # (no frozen_string_literal: an evaluated string has its own magic comment, and most have none)
  out = +"# generated by scripts/mrbbc-eval-units.rb: the sources class_eval of a String ran at build time\n"
  out << "MRBBC_EVAL_UNITS = {}\n"
  out << "MRBBC_ANON_RUNS = {}\n" if units.any? { |u| u['homes'] }
  templates, units = units.partition { |u| u['kind'] == 'template' }
  plain, units = units.partition { |u| u['kind'] == 'eval' }
  plain_eval_units(plain).each_slice(UNIT_CHUNK) do |slice|
    out << "1.times do\n"
    slice.each { |key, body| out << "  MRBBC_EVAL_UNITS[#{key.inspect}] = lambda {\n#{body}\n  }\n" }
    out << "end\n"
  end
  views, units = units.partition { |u| u['kind'] == 'view' }
  views.each_slice(UNIT_CHUNK) do |slice|
    out << "1.times do\n"
    slice.each { |u| out << "  MRBBC_EVAL_UNITS[#{"v:\0#{u['code']}".inspect}] = lambda { |k|\n    k.class_eval {\n#{u['body']}\n    }\n  }\n" }
    out << "end\n"
  end
  units.reject { |u| u['forwarders'] }.each_slice(UNIT_CHUNK) do |slice|
    out << "1.times do\n"
    slice.each do |u|
      if u['kind'] == 'instance'
        # ("i:", the object's class, NUL, the source)
        out << "  MRBBC_EVAL_UNITS[#{"i:#{u['class']}\0#{u['code']}".inspect}] = lambda { |o|\n    o.instance_eval {\n#{u['body']}\n    }\n  }\n"
        next
      end
      singleton = u['kind'] == 'instance_eval'
      anon = u['class'].nil?
      # the runtime's key (mrbbc_eval_string): "s:" for instance_eval, the class's name or "#<anon:N>", NUL, the source
      # ("#<anon>": any anonymous class, the source alone being the key)
      key = "#{'s:' if singleton}#{anon ? (u['anon'] ? "\#<anon:#{u['anon']}>" : '#<anon>') : u['class']}\0#{u['code']}"
      if u['homes']
        out << "  MRBBC_EVAL_UNITS[#{key.inspect}] = lambda { |k|\n#{anonymous_copies(u)}  }\n"
        next
      end
      if u['open']
        # (a string that defines classes: the class opened again, so they are its constants: ConstantScope#define_in)
        out << "  MRBBC_EVAL_UNITS[#{key.inspect}] = lambda { |k|\n    #{u['open']} #{u['class']}\n#{u['body']}\n    end\n  }\n"
        next
      end
      # a named class is a constant the lowering sees (its defs are the program's own); an anonymous one is the argument
      # (as does a class with a private constant in its path, which no other code may name)
      recv = anon || u['private'] ? 'k' : u['class']
      # (sclass: a class_eval of the class's singleton class, which is self there: `class << self` in it is one more level up)
      how = u['sclass'] ? 'singleton_class.class_eval' : singleton ? 'instance_eval' : 'class_eval'
      out << "  MRBBC_EVAL_UNITS[#{key.inspect}] = lambda { |k|\n    #{recv}.#{how} {\n" \
             "#{without_caller_locals(u['body'] || u['code'])}\n    }\n  }\n"
    end
    out << "end\n"
  end
  names = units.select { |u| u['forwarders'] }.flat_map { |u| u['code'].scan(/def (\w+[!?]?)\(/) }.flatten.uniq
  out << forwarders(names) if names.any?
  templates.each { |u| out << TEMPLATES.fetch(u['template']).last }
  out << "MRBBC_EVAL_UNITS.freeze\n"
end

# delegate.rb's DelegateClass builds one string of `def NAME(...); __getobj__.NAME(...); end` from the superclass's method names,
# a list the closed world need not have in CRuby's order: the runtime (mrbbc_eval_string) gives a string without a unit to this
# method, which defines the same methods as the file's own delegating_block does and answers false for any other string. The names
# the boot recorded are loops over literal arrays, which tell the lowering that the program may define them (a call of `size` then
# looks a method up before the builtin); a name it did not record is refused at run time when a call is bound to its builtin.
FORWARDER = /def (\w+[!?]?)\(\.\.\.\); __getobj__\.(?:\1\(\.\.\.\)|__send__\(:\1, \.\.\.\)); end;?/
FORWARDERS = <<~RUBY
  class Module
    def __eval_forwarders(source)
      names = source.scan(/def (\\w+[!?]?)\\(\\.\\.\\.\\); __getobj__\\./).flatten
      plain = names.map { |name| "def \#{name}(...); __getobj__.\#{name}(...); end" }
      guarded = names.map { |name| "def \#{name}(...); __getobj__.__send__(:\#{name}, ...); end" }
      parts = source.split(";def ").map.with_index { |part, index| index == 0 ? part : "def " + part }
      return false unless parts.size == names.size && parts.each_with_index.all? { |part, index| part == plain[index] || part == guarded[index] }

      KNOWN
      names.each { |name| define_method(name.to_sym, ::Delegator.delegating_block(name.to_sym)) }
      true
    end
  end
RUBY
# The operators and writers of the core classes a DelegateClass is made of: DelegateClass itself defines them by run-time name
# (its `special` list), so they are only told to the lowering, in a loop that no source's name matches
FORWARDED_SPECIAL = %w[<=> << & * + - | % +@ -@ < > <= >= [] []= default= default_proc= timeout= sync= lineno= pos= close_on_exec= autoclose=].freeze

# FORWARDERS with the loops over the names
def forwarders(names)
  known = [*names.each_slice(50), FORWARDED_SPECIAL].map do |slice|
    "      %w[#{slice.join(' ')}].each { |name| define_method(name, ::Delegator.delegating_block(name.to_sym)) if names.delete(name) }\n"
  end
  FORWARDERS.sub(/^ *KNOWN\n/) { known.join }
end

# Strings whose text depends on what a database holds (its tables' columns), so the recorded ones are not all: [the file that evaluates
# them, a method that the runtime (mrbbc_eval_string) gives a string without a unit]. Each defines the methods that the string's source
# does, and answers false for any other string.
TEMPLATES = {
  # Action View's Template: module_eval of a method for each template, named after the run (VIEW_METHOD). The unit defines it under the
  # name without the digits, and an alias gives it the name that the run calls.
  'view_template' => [%r{/actionview-[^/]*/lib/action_view/template\.rb\z}, <<~'RUBY'],
    class Module
      def __eval_view_template(source)
        head = source[/\A\s*def _\w+?__+\d+_\d+(?=\(local_assigns, output_buffer)/]
        return false unless head

        name = head.lstrip.delete_prefix("def ")
        plain = name.sub(/__+\d+_\d+\z/, "")
        body = MRBBC_EVAL_UNITS["v:\0def " + plain + source[head.size..]]
        return false unless body

        body.call(self)
        alias_method(name.to_sym, plain.to_sym)
        true
      end
    end
  RUBY
  # mini_sql's DeserializerCache: instance_eval of one string for each list of columns that a query answers
  'row_reader' => [%r{/mini_sql-[^/]*/lib/mini_sql/postgres/deserializer_cache\.rb\z}, <<~'RUBY'],
    class Module
      def __eval_row_reader(source)
        sets = source[/\A\s*def materialize\(pg_result, index\)\n\s*r = self\.new\n\s*(\S.*)\n\s*r\n\s*end\s*\z/, 1]
        return false unless sets

        writers = sets.split("; ").map.with_index do |set, column|
          name = set[/\Ar\.([a-z_]\w*) = pg_result\.getvalue\(index, (?:\d+)\)\z/, 1]
          return false unless name && set.end_with?("(index, #{column})")

          :"#{name}="
        end
        define_singleton_method(:materialize) do |pg_result, index|
          r = new
          writers.each_with_index { |writer, column| r.public_send(writer, pg_result.getvalue(index, column)) }
          r
        end
        true
      end
    end
  RUBY
  # Active Support's CodeGenerator::MethodSet: module_eval of the attribute methods of a model, the reader, the writer and the
  # calls of an attribute's or another attribute's method. A method that has a unit is that one.
  'attribute_methods' => [%r{/activesupport-[^/]*/lib/active_support/code_generator\.rb\z}, <<~'RUBY'],
    class Module
      def __eval_attribute_methods(source)
        magic = "# frozen_string_literal: true\n"
        return false unless source.start_with?(magic + "def ")

        parts = source.delete_prefix(magic).split(";def ").map.with_index { |part, index| index == 0 ? part : "def " + part }
        bodies = parts.map do |part|
          body = MRBBC_EVAL_UNITS["#<anon>\0" + part] || MRBBC_EVAL_UNITS["#<anon>\0" + magic + part] || __attribute_method(part)
          return false unless body

          body
        end
        bodies.each { |body| body.call(self) }
        true
      end

      def __attribute_method(source)
        case source
        when /\Adef ([a-zA-Z_]\w*);  _read_attribute\('(\w+)'\) \{ \|n\| missing_attribute\(n, caller\) \};end\z/
          name, attribute = $1, $2.freeze
          ->(k) { k.define_method(name.to_sym) { _read_attribute(attribute) { |n| missing_attribute(n, caller) } } }
        when /\Adef ([a-zA-Z_]\w*=)\(value\);  _write_attribute\('(\w+)', value\);end\z/
          name, attribute = $1, $2.freeze
          ->(k) { k.define_method(name.to_sym) { |value| _write_attribute(attribute, value) } }
        when /\Adef ([a-zA-Z_]\w*[!?=]?)\((|value|\.\.\.|\*\*options)\);(?:self\.([a-zA-Z_]\w*[!?]?)\(|send\(:'(\w+[!?=]?)'(?:, (?=["v.*])|(?=\))))(?:"(\w+)"(?:, (?=[v.*])|(?=\))))?(|value|\.\.\.|\*\*options)\);end\z/
          name, target, attribute = $1, ($3 || $4).to_sym, $5
          return unless $2 == $6

          first = attribute ? [attribute.freeze].freeze : [].freeze
          if $2 == "..."
            ->(k) { k.define_method(name.to_sym) { |*args, **options, &block| send(target, *first, *args, **options, &block) } }
          elsif $2 == "**options"
            ->(k) { k.define_method(name.to_sym) { |**options| send(target, *first, **options) } }
          elsif $2 == "value"
            ->(k) { k.define_method(name.to_sym) { |value| send(target, *first, value) } }
          else
            ->(k) { k.define_method(name.to_sym) { || send(target, *first) } }
          end
        end
      end
    end
  RUBY
}.freeze

# The name that Action View gives the method of a compiled template: the template's path, then its String#hash and its object_id, which
# differ in each run. The unit's method has the path alone (view_code), and TEMPLATES' view_template gives it the run's name.
VIEW_METHOD = /\A\s*def (_\w+?)__+\d+_\d+(?=\(local_assigns, output_buffer)/

# A compiled template's source without the digits of its method's name, or nil for any other string
def view_code(code)
  code.sub(VIEW_METHOD) { "def #{$1}" } if code.match?(VIEW_METHOD)
end

# The file whose Kernel#eval makes a Proc of a `def` (its self calls are that method's). The strings that other files give to eval have
# units when they do not depend on the caller (ConstantScope#rewrite_plain).
PLAIN_EVAL = '$RUBY/rubylibdir/forwardable.rb'
# The line of forwardable.rb's source that names the caller's file and line: see mrbrt.c's eval_unit_run
FORWARD_WARNING = /::Kernel\.warn .*$/

# [key, body] pairs of the units of Kernel#eval's strings: each by its source ("e:"), and the first of those that differ in the
# warning's text only by the source without it ("w:")
def plain_eval_units(units)
  general = units.select { |u| u['code'].match?(FORWARD_WARNING) }.to_h { |u| ["w:\0#{u['code'].sub(FORWARD_WARNING, '')}", u['body'].sub(FORWARD_WARNING, '::Kernel.warn "forwarding to private method", uplevel: 1')] }
  units.map { |u| ["e:\0#{u['code']}", u['body']] } + general.to_a
end

# A string that may define a class, a module or a constant
DEFINES = /^\s*(?:class|module)\s+[A-Z:]|^\s*[A-Z]\w*\s*(?:\|\|)?=/

# The constants that the sources give to private_constant: [paths, names]. A call in a class body is of that class's constant; a call in
# a method (Active Record's `const_set(:GeneratedAssociationMethods, mod); private_constant :GeneratedAssociationMethods`) is of any
# class's constant of the name.
def private_constants(files)
  require 'prism'
  paths = {}
  names = {}
  visit = lambda do |node, scope, in_def|
    case node
    when Prism::ClassNode, Prism::ModuleNode
      inner = node.constant_path.slice
      scope = inner.start_with?('::') ? inner.delete_prefix('::') : [scope, inner].reject { |part| part.nil? || part.empty? }.join('::')
    when Prism::DefNode then in_def = true
    when Prism::CallNode
      if node.name == :private_constant && (node.receiver.nil? || node.receiver.is_a?(Prism::SelfNode))
        (node.arguments&.arguments || []).grep(Prism::SymbolNode) do |arg|
          in_def ? names[arg.unescaped] = true : paths[[scope, arg.unescaped].compact.join('::')] = true
        end
      end
    end
    node.compact_child_nodes.each { |child| visit.(child, scope, in_def) }
  end
  files.each do |file|
    text = File.binread(file)
    visit.(Prism.parse(text).value, nil, false) if text.include?('private_constant')
  end
  [paths, names]
end

# The strings that Active Support's Module#delegate evaluates (active_support/delegation.rb) for a class body's calls of literal names, in
# the files that the recorded boot did not run: [{class, line, code}, ...]. A call with a prefix, or whose text depends on what the
# target is, has none here (its module_eval is refused at run time).
DELEGATE_RESERVED = %w[class self _ arg args block].freeze
def delegate_strings(file)
  found = []
  visit = lambda do |node, scope|
    case node
    when Prism::DefNode, Prism::SingletonClassNode then next
    when Prism::ClassNode, Prism::ModuleNode
      inner = node.constant_path.slice
      scope = inner.start_with?('::') ? inner.delete_prefix('::') : [scope, inner].compact.join('::')
    when Prism::CallNode
      *names, options = node.name == :delegate && node.receiver.nil? && scope ? node.arguments&.arguments.to_a : []
      options = options.is_a?(Prism::KeywordHashNode) ? options.elements.to_h { |e| e.is_a?(Prism::AssocNode) ? [e.key.slice, e.value] : [nil, nil] } : {}
      target = options['to:']
      if target.is_a?(Prism::SymbolNode) && !DELEGATE_RESERVED.include?(target.unescaped) && names.any? && names.all?(Prism::SymbolNode) &&
         (options.keys - %w[to: allow_nil: private:]).empty? && [options['allow_nil:'], options['private:']].compact.all? { |v| %w[true false].include?(v.slice) }
        to = target.unescaped
        lines = options['private:']&.slice == 'true' ? ['self.private'] : []
        names.map(&:unescaped).each do |name|
          args = name.match?(/[^\]]=\z/) ? 'arg' : '...'
          lines << "def #{name}(#{args})" << "  _ = #{to}"
          lines.concat(if options['allow_nil:']&.slice == 'true'
                         ["  if !_.nil? || nil.respond_to?(:#{name})", "    _.#{name}(#{args})", '  end', 'end']
                       else
                         ["  _.#{name}(#{args})", 'rescue ::NoMethodError => e', "  if _.nil? && e.name == :#{name}",
                          "    ::Kernel.raise ::ActiveSupport::DelegationError.nil_target(:#{name}, :'#{to}')", '  else', '    ::Kernel.raise', '  end', 'end']
                       end)
        end
        found << { class: scope, line: node.location.start_line, code: lines.join(';') }
      end
    end
    node.compact_child_nodes.each { |child| visit.(child, scope) }
  end
  text = File.read(file, encoding: Encoding::UTF_8)
  visit.(Prism.parse(text).value, nil) if text.include?('delegate')
  found
end

# The units of a recorded boot's manifest: [units, {reason => count} of the strings left out]
def from_manifest(manifest)
  require_relative 'discourse-world-sources'
  require_relative 'eval_unit_scope'
  manifest = File.expand_path(manifest)
  data = JSON.parse(File.read(manifest, encoding: Encoding::UTF_8))
  base = File.dirname(manifest)
  gemroot = File.join(base, "gems/ruby/#{RbConfig::CONFIG['ruby_version']}")
  place = lambda do |path|
    return path.sub('$WORLD', data.fetch('root')).sub('$RUBY/rubylibdir', RbConfig::CONFIG['rubylibdir']) unless path.start_with?('$GEM/')

    %W[#{gemroot}/gems #{gemroot}/bundler/gems #{RbConfig::CONFIG['prefix']}/lib/ruby/gems/#{RbConfig::CONFIG['ruby_version']}/gems].map { |d| File.join(d, path.delete_prefix('$GEM/')) }.find { |f| File.file?(f) }
  end
  files, = DiscourseWorldSources.list(manifest)
  waiting = DiscourseWorldSources.autoload_paths(data, gemroot).map(&place)
  files += waiting
  compiled = files.to_h { |f| [f, true] }
  ancestors = data.fetch('owner_ancestors').to_h { |o| [o['owner'], o['ancestors']] }.select { |name, _| name.match?(/\A[A-Z]/) }
  scope = ConstantScope.new(files.drop(1), ancestors)
  private_paths, private_names = private_constants(compiled.keys.select { |f| File.file?(f) })
  left = Hash.new(0)
  seen = {}
  homes = {} # an anonymous receiver that a string defines modules in => the number of the module that stands for it
  skip = lambda do |reason|
    left[reason] += 1
    nil
  end
  # marks a unit of a class without a name whose string has another BODY in another such class: neither is right for both
  differs = lambda do |unit, body|
    unit['differs'] = true if unit['body'] != body
    nil
  end
  rows = [*data['recorder_compilations'], *data.fetch('compilations')]
  waiting.each do |file|
    delegate_strings(file).each do |d|
      rows << { 'kind' => 'eval', 'receiver_kind' => 'module', 'receiver' => d[:class], 'caller' => file, 'path' => file, 'line' => d[:line], 'text' => d[:code] }
    end
  end
  text = ->(c) { c['text'] || File.read(File.join(base, c.fetch('source')), encoding: Encoding::UTF_8) }
  # (a string's own classes and constants, which later strings and the string itself read)
  rows.each do |c|
    next unless c['kind'] == 'eval'
    if c['receiver_kind'] == 'instance'
      # (the classes it opens are named from the top)
      scope.add(text.(c), nil)
      next
    end
    next unless c['receiver_kind'] == 'module' && c['receiver'].match?(/\A[A-Z]\w*(::[A-Z]\w*)*\z/)

    code = text.(c)
    scope.add(code, c['receiver']) if code.match?(DEFINES)
  end
  units = rows.flat_map do |c|
    next [] unless c['kind'] == 'eval'

    # forwardable.rb's `eval(string, nil, ...)` makes each delegator's Proc: the unit is its source, run as an expression
    plain = c['receiver_kind'].nil?
    next [] unless plain || %w[module instance].include?(c['receiver_kind'])

    file = place.(c.fetch('caller'))
    next skip.('its caller is not in the world') unless compiled.key?(file)

    if plain
      code = text.(c)
      begin
        line = c.fetch('line')
        body = c.fetch('caller') == PLAIN_EVAL ? scope.rewrite(code, 'Forwardable', file, line) : scope.rewrite_plain(code, file, line)
        # (the unit is found by its source alone)
        next (skip.('two files read it differently') if seen[code] != body) if seen.key?(code)

        seen[code] = body
        next { 'kind' => 'eval', 'class' => nil, 'code' => code, 'body' => body }
      rescue ConstantScope::Unsupported => e
        next skip.(e.message)
      end
    end

    # instance_eval of an object (a Discourse plugin.rb, whose self is its Plugin::Instance): the unit takes the object
    if c['receiver_kind'] == 'instance'
      name = c.fetch('receiver')
      next skip.('not a class name') unless name.match?(/\A[A-Z]\w*(::[A-Z]\w*)*\z/)

      code = text.(c)
      next if seen[[:instance, name, code]]

      seen[[:instance, name, code]] = true
      begin
        next { 'kind' => 'instance', 'class' => name, 'code' => code, 'body' => scope.rewrite_instance(code, name, file, c.fetch('line'), place.(c.fetch('path')) || c.fetch('path')) }
      rescue ConstantScope::Unsupported => e
        next skip.(e.message)
      end
    end

    name = receiver = c.fetch('receiver')
    kind = 'class_eval'
    if (m = /\A#<Class:([A-Z][\w:]*)>\z/.match(name))
      name = m[1]
      kind = 'instance_eval'
    end
    # an anonymous class or module, or its singleton class: the unit takes the class, whichever it is
    if name.start_with?('#<')
      kind = 'instance_eval' if name.start_with?('#<Class:#<')
      name = nil
    elsif !name.match?(/\A[A-Z]\w*(::[A-Z]\w*)*\z/)
      next skip.('not a class name')
    end

    code = text.(c)
    if name.nil? && (view = view_code(code))
      begin
        body = scope.rewrite(view, nil, file, c.fetch('line'), c['receiver_scope'])
        next differs.(seen[[:view, view]], body) if seen[[:view, view]]

        next seen[[:view, view]] = { 'kind' => 'view', 'class' => nil, 'code' => view, 'body' => body }
      rescue ConstantScope::Unsupported => e
        next skip.(e.message)
      end
    end
    # (a string of several methods is a unit for each: mrbrt.c's mrbbc_eval_string finds them in any order)
    # A delegate.rb string is left whole: FORWARDERS.
    (code.gsub(FORWARDER, '').empty? ? [code] : ConstantScope.method_parts(code)).filter_map do |part|
      # (a string of whole modules run in an anonymous one, again for each loader that wants its own copy: anonymous_loader.rb)
      if name.nil? && kind == 'class_eval' && (names = ConstantScope.definitions_only(part))
        home = homes[receiver] ||= homes.size + 1
        if (unit = seen[[kind, name, part]])
          unit['homes'] |= [home]
          next
        end
        # (the file the string says it is, whose own evaluated strings are the world's too)
        from = place.(c.fetch('path'))
        compiled[from] = true if from
        body = ConstantScope.with_file(part, from || c.fetch('path'))
        next seen[[kind, name, part]] = { 'kind' => kind, 'class' => nil, 'anon' => nil, 'code' => part, 'body' => body, 'homes' => [home], 'names' => names }
      end
      if (unit = seen[[kind, name, part]])
        # (another class without a name may find the string's constants elsewhere)
        if name.nil? && unit.is_a?(Hash) && unit['scope'] != c['receiver_scope']
          differs.(unit, scope.rewrite(part, name, file, c.fetch('line'), c['receiver_scope']))
        end
        next
      end

      seen[[kind, name, part]] = true
      next { 'kind' => kind, 'class' => nil, 'code' => part, 'forwarders' => true } if name.nil? && part.gsub(FORWARDER, '').empty?

      if kind == 'class_eval' && ConstantScope.defines?(part)
        open, body = scope.define_in(part, name, file, c.fetch('line'))
        next { 'kind' => kind, 'class' => name, 'anon' => 0, 'code' => part, 'body' => body, 'open' => open }
      end

      unit = { 'kind' => kind, 'class' => name, 'anon' => name ? 0 : nil, 'code' => part, 'body' => scope.rewrite(part, name, file, c.fetch('line'), c['receiver_scope']) }
      if name.nil? && c['receiver_scope']
        unit['scope'] = c['receiver_scope']
        seen[[kind, name, part]] = unit
      end
      parts = name.to_s.split('::')
      unit['sclass'] = true if name && kind == 'instance_eval'
      unit['private'] = true if parts.each_index.any? { |i| private_names[parts[i]] || private_paths[parts[0..i].join('::')] }
      unit
    rescue ConstantScope::Unsupported => e
      skip.(e.message)
    end
  end.compact
  units.reject! { |u| u['differs'] && skip.('two classes without a name read it differently').nil? }
  units.each { |u| u.delete('scope') }
  TEMPLATES.each { |name, (file, _)| units << { 'kind' => 'template', 'template' => name } if compiled.keys.any? { |f| f.match?(file) } }
  [units, left]
end

# A program that is several files concatenated, each after a `# ---- PATH` line (a closed world's sources in load order), is
# split back into those files when the runtime keeps source positions (RT_CFLAGS=-DMRBBC_SOURCE_POSITIONS=1) or SPLIT=1 is
# in the environment: they are compiled as separate files (ScriptWorldMrbbcBuild.lower_ir takes a list), so a frame of an
# uncaught error's backtrace names its own file and line. The text before the first marker is "prelude.rb". The names are the
# paths made relative (a gem's from its own directory); the compile runs in DIR, where the parts are written. Returns [names, ...]; the
# program itself when it has no marker.
MARKER = /\A# ---- (.+)\z/

def split_marked(program, dir)
  parts = []
  File.foreach(program, encoding: "UTF-8") do |line|
    if (m = MARKER.match(line.chomp.scrub)) then parts << [m[1], +'']
    else
      (parts << ['prelude.rb', +''] if parts.empty?)
      parts.last[1] << line
    end
  end
  return [program] unless parts.size > 1 && parts.any? { |name, _| name != 'prelude.rb' }

  seen = {}
  parts.map do |name, text|
    # relative, so the compile reads the part (an absolute name is the real file); a gem's path from its directory: "gems/NAME-V/lib/..."
    rel = name == 'prelude.rb' ? name : name.sub(%r{\A/+}, '').sub(%r{\A.*/gems/(?=[^/]+-\d[^/]*/)}, '')
    rel = "#{seen[rel] += 1}-#{rel}" if seen.key?(rel)
    seen[rel] ||= 0
    FileUtils.mkdir_p(File.dirname(File.join(dir, rel)))
    File.binwrite(File.join(dir, rel), text)
    rel
  end
end

# --interp: discover without CRuby, in nfcast-rb, to a fixed point (see the head of this file)
def discover_interp(program, out, args, max_rounds: 20)
  require_relative '../bc2cpp/tools/script_world/mrbbc_build'
  require_relative 'mrbbc-world-dump'
  nfcast = MrbbcWorldDump.nfcast_tool
  units = []
  files, program = program_sources(program)
  max_rounds.times do |round|
    Dir.mktmpdir('mrbbc-eval-interp') do |dir|
      unit_rb = File.join(dir, 'units.rb')
      File.write(unit_rb, generate(units))
      ir = File.join(dir, 'program.ir')
      # a round has not seen every string yet: the calls of the methods they define are looked up at run time, not refused
      ENV['MRBBC_LOWER_UNKNOWN_SENDS'] = '1'
      if files != [program]
        # a list of sources (scripts/mrbbc-gem-sources.rb's): the files are separate already, so a frame names its own file
        File.binwrite(ir, ScriptWorldMrbbcBuild.lower_ir(sources: [unit_rb, *files], dir: dir))
      else
        split = ENV['SPLIT'] == '1' || ENV.fetch('RT_CFLAGS', '').include?('MRBBC_SOURCE_POSITIONS=1')
        names = split ? split_marked(program, dir) : [program]
        # (the parts' names are relative to DIR, where the compile runs, so a backtrace names them as they are)
        sources = names == [program] ? [unit_rb, program] : ['units.rb', *names]
        File.binwrite(ir, Dir.chdir(names == [program] ? Dir.pwd : dir) { ScriptWorldMrbbcBuild.lower_ir(sources: sources, dir: dir) })
      end
      rec = File.join(dir, 'record.jsonl')
      status = nil
      Open3.popen3({ 'MRBBC_EVAL_RECORD' => rec, 'NFCAST_RB_TIER' => 'off' }, nfcast, ir, *args,
                   chdir: File.dirname(program)) do |i, o, e, t|
        i.close
        outr = Thread.new { o.read }
        errr = Thread.new { e.read }
        status = t.value
        stdout = outr.value
        stderr = errr.value
        $stderr.write("discover --interp round #{round + 1}: #{status.success? ? 'ran' : "exited #{status.exitstatus}"}, " \
                      "#{units.size} unit(s)\n")
        $stderr.write(stderr.lines.map { |l| "  | #{l}" }.join) unless status.success?
        @last_stdout = stdout
      end
      seen = File.file?(rec) ? File.readlines(rec).map { |l| JSON.parse(l) } : []
      fresh = seen.reject { |r| units.any? { |u| u.values_at('kind', 'class', 'anon', 'code') == r.values_at('kind', 'class', 'anon', 'code') } }
      fresh.each { |r| r['kind'] = 'class_eval' if r['kind'] == 'module_eval' }
      fresh = fresh.uniq { |r| r.values_at('kind', 'class', 'anon', 'code') }.reject do |r|
        units.any? { |u| u.values_at('kind', 'class', 'anon', 'code') == r.values_at('kind', 'class', 'anon', 'code') }
      end
      if fresh.empty?
        File.write(out, JSON.pretty_generate(units))
        abort "discover --interp: #{program} failed (#{status.exitstatus}) with all of its #{units.size} unit(s)" unless status.success?
        return @last_stdout
      end
      units.concat(fresh)
    end
  end
  abort "discover --interp: no fixed point after #{max_rounds} rounds (#{units.size} units)"
end

return unless $PROGRAM_NAME == __FILE__ # (required by a test)

mode = ARGV.shift
output = nil
if (i = ARGV.index('-o'))
  output = ARGV[i + 1]
  ARGV.slice!(i, 2)
end
case mode
when 'discover'
  interp = !ARGV.delete('--interp').nil?
  program = ARGV.shift or abort 'usage: mrbbc-eval-units.rb discover [--interp] PROGRAM.rb|SOURCES.txt [-o UNITS.json]'
  ARGV.shift if ARGV.first == '--'
  (interp ? method(:discover_interp) : method(:discover)).call(program, output || 'units.json', ARGV)
when 'manifest'
  src = ARGV.shift or abort 'usage: mrbbc-eval-units.rb manifest MANIFEST.json [-o UNITS.json]'
  units, left = from_manifest(src)
  File.write(output || 'units.json', JSON.pretty_generate(units))
  warn "manifest: #{units.size} units", *left.map { |reason, n| "  #{n} left out: #{reason}" }
when 'generate'
  src = ARGV.shift or abort 'usage: mrbbc-eval-units.rb generate UNITS.json [-o units.rb]'
  text = generate(JSON.parse(File.read(src)))
  output ? File.write(output, text) : puts(text)
else
  abort 'usage: mrbbc-eval-units.rb discover|manifest|generate ...'
end
