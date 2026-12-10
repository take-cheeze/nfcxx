# frozen_string_literal: true
# The pure-Ruby half of Prism for the native mrbc_rb (docs/notes/mrbc-rb-native.md): the gem's own node.rb, node_ext.rb,
# parse_result.rb and serialize.rb, copied from the installed gem (the Gemfile.lock pin) with the methods that the mrbbc
# lowering cannot take, and that mrbc_rb never calls, taken out. Nothing is rewritten in place: a method is either kept
# byte for byte or removed whole (with an alias of it), and prism_shim.rb defines the few that mrbc_rb needs in a form
# the lowering takes. Run under CRuby with the prism gem (bundle exec): it parses the files with Prism to find the
# definitions.
#
#   ruby prism_ruby.rb OUT_DIR       writes OUT_DIR/{node,node_ext,parse_result,serialize}.rb and prints their paths
#   ruby prism_ruby.rb --files       prints the gem's files the output is made from (the build's inputs)
require 'prism'

module MrbcRbNativePrism
  FILES = %w[node node_ext parse_result serialize].freeze

  # Methods removed: [class or module name (nil: any), method name]. A `self.` method is named "self.NAME".
  REMOVE = {
    'node' => [
      # the visitors, printers, relocation and tree search: mrbc_rb uses none of them (deconstruct_keys stays: Annotations'
      # fingerprint reads a node's fields with it)
      [nil, 'accept'], [nil, 'inspect'], [nil, 'pretty_print'], [nil, 'to_dot'], [nil, 'tunnel'], [nil, 'each_child_node'],
      [nil, 'comment_targets'], [nil, '==='], [nil, 'save'], [nil, /\Asave_/], [nil, 'self.fields'],
      [nil, 'breadth_first_search'], [nil, 'breadth_first_search_all'],
      # Node's abstract stand-ins (raise NoMethodError naming the receiver): every subclass defines its own
      ['Node', 'child_nodes'], ['Node', 'compact_child_nodes'], ['Node', 'type'], ['Node', 'self.type']
    ],
    'node_ext' => [
      [nil, 'deprecated'], ['RationalNode', 'value'], ['ImaginaryNode', 'value'], [nil, 'to_interpolated'],
      # the deprecated readers (they warn through Kernel#warn) and CallNode#full_message_loc (Location#adjoin)
      [:calls, 'deprecated'], [:calls, 'adjoin']
    ],
    'parse_result' => [
      [nil, 'pretty_print'], [nil, 'deprecated'], ['Location', 'adjoin'],
      # Array#bsearch_index: prism_shim.rb has the same searches as loops
      ['Source', 'find_line'], ['CodeUnitsCache', '[]'],
      # ParseResult#mark_newlines! (a visitor) and the autoloads of its helpers (and their private_constant), which mrbc_rb
      # does not use
      [:calls, 'accept'], [:statement, 'autoload'], [:statement, 'private_constant']
    ],
    'serialize' => [
      # String#unpack1 with offset:, and the per-node lambdas of the engines other than CRuby (prism_shim.rb)
      ['ConstantPool', 'get'], ['Loader', 'define_load_node_lambdas']
    ]
  }.freeze

  # Lines replaced (each must occur once): the engine tests of serialize.rb, decided for mrbbc, whose RUBY_ENGINE is not
  # "ruby" but which runs the CRuby branch's single load_node best; FastStringIO is the plain-Ruby reader (no StringIO).
  SUBST = {
    'serialize' => {
      'if RUBY_ENGINE == "truffleruby"' => 'if true # mrbbc: FastStringIO',
      'define_load_node_lambdas if RUBY_ENGINE != "ruby"' => '# mrbbc: one load_node, no lambdas',
      'if RUBY_ENGINE == "ruby"' => 'if true # mrbbc: the case form of load_node'
    }
  }.freeze

  def self.gem_lib = File.join(Gem.loaded_specs.fetch('prism').full_gem_path, 'lib', 'prism')

  def self.source_path(name) = File.join(gem_lib, "#{name}.rb")

  # rule: [class, name] removes the definition; [:calls, name] every definition whose body calls name; [:statement, name] every
  # call of name outside a definition (a class body's autoload)
  def self.matches?(rule, scope, name, node)
    klass, meth = rule
    return calls?(node, meth) if klass == :calls
    return false if klass == :statement
    return false if klass && klass != scope
    meth.is_a?(Regexp) ? meth.match?(name) : meth == name
  end

  def self.calls?(node, name)
    return true if node.is_a?(Prism::CallNode) && node.name.to_s == name
    node.compact_child_nodes.any? { |c| calls?(c, name) }
  end

  # The byte ranges (whole lines) of the definitions of +name+'s file that REMOVE lists.
  def self.removals(name, source)
    rules = REMOVE.fetch(name)
    ranges = []
    removed = Hash.new { |h, k| h[k] = [] }
    walk = lambda do |node, scope|
      case node
      when Prism::ClassNode, Prism::ModuleNode
        inner = node.constant_path.slice.split('::').last
        node.compact_child_nodes.each { |c| walk.call(c, inner) }
        return
      when Prism::DefNode
        full = node.receiver ? "self.#{node.name}" : node.name.to_s
        if rules.any? { |r| matches?(r, scope, full, node) }
          ranges << node.location
          removed[scope] << node.name.to_s unless node.receiver
        end
        return
      when Prism::CallNode
        if !node.receiver && rules.any? { |k, m| k == :statement && m == node.name.to_s }
          ranges << node.location
          return
        end
      end
      node.compact_child_nodes.each { |c| walk.call(c, scope) }
    end
    tree = Prism.parse(source).value
    walk.call(tree, nil)
    # `alias new old` of a removed old, in the same class
    alias_walk = lambda do |node, scope|
      case node
      when Prism::ClassNode, Prism::ModuleNode
        inner = node.constant_path.slice.split('::').last
        node.compact_child_nodes.each { |c| alias_walk.call(c, inner) }
        return
      when Prism::AliasMethodNode
        ranges << node.location if removed[scope].include?(node.old_name.unescaped)
        return
      end
      node.compact_child_nodes.each { |c| alias_walk.call(c, scope) }
    end
    alias_walk.call(tree, nil)
    ranges
  end

  # +source+ without the definitions removals lists: each whole line range becomes blank lines, so line numbers stay.
  def self.trim(name, source)
    out = source.b
    removals(name, source).sort_by(&:start_offset).reverse_each do |loc|
      first = out.rindex("\n", loc.start_offset - 1)
      first = first ? first + 1 : 0
      last = out.index("\n", loc.end_offset) || out.bytesize
      text = out.byteslice(first, last - first)
      out = out.byteslice(0, first) + ("\n" * text.count("\n")) + out.byteslice(last..)
    end
    out = split_load_node(out) if name == 'serialize'
    SUBST.fetch(name, {}).each do |from, to|
      raise "#{name}.rb: #{from.inspect} occurs #{out.scan(from).size} times" unless out.scan(from).size == 1

      out = out.sub(from) { to }
    end
    out
  end

  # Loader#load_node (the CRuby form, the first definition): one `case type` of 151 branches, each a node's constructor call
  # with its fields' loads as arguments (DefNode's first skips a word). As one method it lowers to about a million lines of QBE IL, more than QBE compiles
  # in the memory of a usual machine, so each branch becomes a method of its own, load_node_N(constant_pool, encoding,
  # freeze, node_id, location), with the branch's statements as its body (the same calls in the same order), and the case
  # calls it.
  def self.split_load_node(source)
    tree = Prism.parse(source).value
    defn = nil
    find = lambda do |node|
      return if defn
      if node.is_a?(Prism::DefNode) && node.name == :load_node && node.body&.body&.any?(Prism::LocalVariableWriteNode)
        defn = node
        return
      end
      node.compact_child_nodes.each { |c| find.call(c) }
    end
    find.call(tree)
    raise 'serialize.rb: no case form of load_node' unless defn

    kase = nil
    find_case = lambda do |node|
      return if kase
      return kase = node if node.is_a?(Prism::CaseNode)
      node.compact_child_nodes.each { |c| find_case.call(c) }
    end
    find_case.call(defn)
    params = 'constant_pool, encoding, freeze, node_id, location'
    methods = +''
    edits = kase.conditions.map do |w|
      raise 'serialize.rb: unexpected load_node branch' unless w.conditions.size == 1 && w.conditions[0].is_a?(Prism::IntegerNode) && w.statements
      n = w.conditions[0].value
      expr = w.statements
      methods << "\n        def load_node_#{n}(#{params})\n          #{expr.slice}\n        end\n"
      [expr.location, "load_node_#{n}(#{params})"]
    end
    out = source.b
    edits.sort_by { |loc, _| loc.start_offset }.reverse_each do |loc, text|
      out = out.byteslice(0, loc.start_offset) + text.b + out.byteslice(loc.end_offset..)
    end
    # the branch methods follow load_node's end (offsets before the edits: the def ends after every edit)
    shift = edits.sum { |loc, text| text.bytesize - loc.length }
    at = defn.location.end_offset + shift
    out.byteslice(0, at) + methods.b + out.byteslice(at..)
  end

  def self.write(dir)
    require 'fileutils'
    FileUtils.mkdir_p(dir)
    FILES.map do |name|
      path = File.join(dir, "#{name}.rb")
      File.binwrite(path, trim(name, File.read(source_path(name))))
      path
    end
  end
end

if $PROGRAM_NAME == __FILE__
  if ARGV == ['--files']
    puts MrbcRbNativePrism::FILES.map { |n| MrbcRbNativePrism.source_path(n) }
  elsif ARGV.size == 1
    puts MrbcRbNativePrism.write(ARGV[0])
  else
    abort 'usage: prism_ruby.rb OUT_DIR | --files'
  end
end
