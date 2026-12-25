# frozen_string_literal: true

# The names of an evaluated string, spelled out for its compiled unit (scripts/mrbbc-eval-units.rb manifest).
#
# class_eval of a String runs it with the class as the scope of its constants and class variables; a unit is a block at the
# top level, whose scope is Object. ConstantScope collects the constants the world's sources define (class, module and
# constant assignments, with the names around them) and rewrites a string: a constant found in the class, in the scopes
# around the class_eval call, or in the class's ancestors becomes its full name (`FROZEN_EMPTY_ARRAY` to
# `::ActiveRecord::QueryMethods::FROZEN_EMPTY_ARRAY`), and `@@x` becomes class_variable_get or class_variable_set of the class. A
# name found in none of them is left as it is: the unit's scope finds a top-level constant, and raises NameError for the rest.
require 'digest'
require 'prism'
require_relative '../bc2cpp/tools/mrbc_rb/file_part'

class ConstantScope
  # a string that a unit cannot run as its class would (it defines a constant or a class): the reason
  class Unsupported < StandardError; end

  # The methods of a source that only defines several, joined by `;` (ActiveSupport's delegate): one source for each
  # `def ... end`, where the runtime splits it (mrbrt.c's eval_part_end). Any other source is one part.
  def self.method_parts(code)
    parts = code.split(/(?<=;)(?=def )/)
    return [code] if parts.size == 1

    result = Prism.parse(code)
    defs = result.value.statements.body
    return [code] unless result.success? && defs.all? { |node| node.is_a?(Prism::DefNode) && node.receiver.nil? }

    parts = parts.map { |part| part.delete_suffix(';') }
    parts == defs.map(&:slice) ? parts : [code]
  end

  # Whether a string defines a class, a module or a constant (not in a method)
  def self.defines?(code)
    found = lambda do |node|
      case node
      when Prism::DefNode then false
      when Prism::ClassNode, Prism::ModuleNode, Prism::ConstantWriteNode, Prism::ConstantOrWriteNode, Prism::ConstantPathWriteNode then true
      else node.compact_child_nodes.any?(&found)
      end
    end
    found.call(Prism.parse(code).value)
  end

  # The names of the modules, classes and constants a string defines when it does nothing else but require files and call methods of constants, or nil
  def self.definitions_only(code)
    body = Prism.parse(code).value.statements.body
    return if body.empty?

    names = body.filter_map do |node|
      case node
      when Prism::CallNode # require "x", or a call on a constant (Sanitizer::Version.class_eval do ... end)
        next if node.receiver.nil? ? node.name == :require : (node.receiver.is_a?(Prism::ConstantPathNode) || node.receiver.is_a?(Prism::ConstantReadNode))

        return
      when Prism::ModuleNode, Prism::ClassNode then node.constant_path.is_a?(Prism::ConstantReadNode) ? node.constant_path.name : (return)
      when Prism::ConstantWriteNode then node.name
      else return
      end
    end
    names.map(&:to_s).uniq
  end

  # The string with its __FILE__ and __dir__ spelled out
  def self.with_file(code, file)
    edits = []
    find = lambda do |node|
      edits << [node.location, file] if node.is_a?(Prism::SourceFileNode)
      edits << [node.location, File.dirname(file)] if node.is_a?(Prism::CallNode) && node.name == :__dir__ && node.receiver.nil?
      node.compact_child_nodes.each(&find)
    end
    find.call(Prism.parse(code).value)
    out = code.b
    edits.sort_by { |loc, _| -loc.start_offset }.each { |loc, text| out[loc.start_offset...loc.end_offset] = text.b.dump }
    out.force_encoding(code.encoding)
  end

  # files: the world's sources; ancestors: {class name => [ancestor names]}, of the boot
  def initialize(files, ancestors)
    @ancestors = ancestors
    @constants = {}
    @kinds = {}
    @nesting = {}
    ancestors.each_key { |name| @constants[name] = true }
    files.each { |f| collect(Prism.parse_file(f).value, []) }
    @nested = @constants.keys.filter_map { |k| [k[/::(\w+)\z/, 1], true] if k.include?('::') }.to_h
  end

  # The string as the body of a block at the top level. name: the class (nil: an anonymous one, whose own scope and ancestors are
  # not known: a constant that is not in the scopes of the call must be one no class of the world has); file, line: the
  # class_eval call
  # ANONYMOUS: what the recorder says of a class without a name ({'ancestors' => names, 'constants' => those of its unnamed ancestors})
  def rewrite(code, name, file, line, anonymous = nil)
    scopes = [name, *nesting(file, line)].compact.uniq
    @anonymous = anonymous unless name
    edits = []
    visit(Prism.parse(code).value, name, scopes, edits)
    apply(code, edits)
  ensure
    @anonymous = nil
  end

  # The string that instance_eval runs with an instance of the class name, as the body of a block that instance_eval runs. The scopes
  # around the call are those of its constants and of the classes it opens. Those are named from the top (`module ::Chat`): a bare one is
  # a constant of the instance's singleton class, which has a top-level name of its own here, one that no other source reads
  # (MRBBC_OWN_<digest>_NAME). path: the file that the string says it is.
  def rewrite_instance(code, name, file, line, path)
    edits = []
    root = Prism.parse(code).value
    @own = {}
    walk(root) { |n| @own[n.constant_path.name] = "MRBBC_OWN_#{Digest::SHA256.hexdigest(code)[0, 8].upcase}_#{n.constant_path.name}" if n.is_a?(Prism::ClassNode) && n.constant_path.is_a?(Prism::ConstantReadNode) }
    instance_visit(root, [], [name, *nesting(file, line)].uniq, edits)
    body = ConstantScope.with_file(apply(code, edits), path)
    MrbcRb::FilePart.absolute_requires(body, File.dirname(path))
  end

  private

  def instance_visit(node, own, around, edits)
    case node
    when Prism::SourceLineNode then raise Unsupported, 'reads its line'
    when Prism::ClassNode, Prism::ModuleNode
      path = full_path(node.constant_path) or raise Unsupported, 'defines a class of a computed scope'
      if own.empty? && !path.include?('::')
        raise Unsupported, 'defines a module in a singleton class' unless node.is_a?(Prism::ClassNode)

        path = "::#{@own.fetch(node.name)}"
        edits << [node.constant_path.location.start_offset, node.constant_path.location.end_offset, path]
      end
      instance_visit(node.superclass, own, around, edits) if node.is_a?(Prism::ClassNode) && node.superclass
      instance_visit(node.constant_path.parent, own, around, edits) if node.constant_path.is_a?(Prism::ConstantPathNode) && node.constant_path.parent
      instance_visit(node.body, [absolute(path, own), *own], around, edits) if node.body
      return
    when Prism::ConstantWriteNode, Prism::ConstantOrWriteNode, Prism::ConstantTargetNode
      raise Unsupported, 'assigns a constant of a singleton class' if own.empty?
    when Prism::ClassVariableReadNode, Prism::ClassVariableWriteNode, Prism::ClassVariableOrWriteNode
      raise Unsupported, 'a class variable of an instance' if own.empty?
    when Prism::ConstantReadNode
      unless own.any? { |s| @constants.key?("#{s}::#{node.name}") }
        full = @own.key?(node.name) ? "::#{@own[node.name]}" : resolve(node.name, around)
      end
      edits << [node.location.start_offset, node.location.end_offset, full] if full
    end
    node.compact_child_nodes.each { |c| instance_visit(c, own, around, edits) }
  end

  def apply(code, edits)
    out = code.b
    edits.sort_by { |from, _, _| -from }.each { |from, to, text| out[from...to] = text.b }
    out.force_encoding(code.encoding)
  end

  public

  # The constants a string defines when the class runs it, for the strings that read them (define_in rewrites it)
  def add(code, name) = collect(Prism.parse(code).value, [name])

  # ['class' or 'module', body]: the string as the body of the class, opened again, for one that defines classes or constants. The class
  # and those the string opens are its lexical scopes, so only a constant of the scopes around the class_eval call is spelled out.
  def define_in(code, name, file, line)
    raise Unsupported, 'defines a class or module in an anonymous one' if name.nil?
    raise Unsupported, 'defines a class or module in a class the sources do not open' unless @kinds.key?(name)

    edits = []
    define_visit(Prism.parse(code).value, [name], nesting(file, line) - [name], edits)
    [@kinds[name], apply(code, edits)]
  end

  # Kernel's functions that a string may call without a receiver whatever self is
  FUNCTIONS = %i[lambda proc raise format sprintf require loop catch throw Integer Float String Array Rational Complex].freeze

  # A string that Kernel#eval ran at line of file, as an expression at the top level. It must not depend on the call's binding: no
  # variable or method of the caller, no self, and no constant when the call gives a binding that is not the caller's own (an ERB template
  # without tags).
  def rewrite_plain(code, file, line)
    calls = []
    walk(Prism.parse_file(file).value) { |n| calls << n if n.is_a?(Prism::CallNode) && n.name == :eval && n.location.start_line <= line && n.location.end_line >= line }
    raise Unsupported, 'eval called from an unknown place' unless calls.size == 1

    given = calls.first.arguments&.arguments&.at(1)
    own = given.nil? || given.is_a?(Prism::NilNode) || (given.is_a?(Prism::CallNode) && given.name == :binding && given.receiver.nil?)
    result = Prism.parse(code)
    raise Unsupported, 'eval of a string that does not parse alone' unless result.success?

    walk(result.value) do |n|
      caller_part = case n
                    when Prism::CallNode then n.receiver.nil? && (n.variable_call? || !FUNCTIONS.include?(n.name))
                    when Prism::SelfNode, Prism::InstanceVariableReadNode, Prism::InstanceVariableWriteNode, Prism::ClassVariableReadNode,
                         Prism::SuperNode, Prism::ForwardingSuperNode, Prism::YieldNode, Prism::ReturnNode then true
                    end
      raise Unsupported, 'eval of a string that reads its caller' if caller_part
      raise Unsupported, 'eval with the binding of another place' if !own && (n.is_a?(Prism::ConstantReadNode) || n.is_a?(Prism::ConstantPathNode) || n.is_a?(Prism::DefNode))
    end
    rewrite(code, nesting(file, line).first || 'Object', file, line)
  end

  private

  def walk(node, &block)
    block.call(node)
    node.compact_child_nodes.each { |c| walk(c, &block) }
  end

  def full_path(node)
    case node
    when Prism::ConstantReadNode then node.name.to_s
    when Prism::ConstantPathNode
      return "::#{node.name}" if node.parent.nil?

      parent = full_path(node.parent)
      parent && "#{parent}::#{node.name}"
    end
  end

  # the full name of a constant path written in the scopes (innermost first)
  def absolute(path, scopes)
    return path.delete_prefix('::') if path.start_with?('::')

    head, rest = path.split('::', 2)
    return [scopes.first, path].compact.join('::') if rest.nil?

    owner = scopes.find { |s| @constants.key?("#{s}::#{head}") }
    owner ? "#{owner}::#{path}" : path
  end

  def collect(node, scopes)
    case node
    when Prism::ClassNode, Prism::ModuleNode
      path = full_path(node.constant_path) or return
      name = absolute(path, scopes)
      @constants[name] = true
      @kinds[name] = node.is_a?(Prism::ClassNode) ? 'class' : 'module'
      collect(node.body, [name, *scopes]) if node.body
      return
    when Prism::ConstantWriteNode, Prism::ConstantOrWriteNode
      @constants[[scopes.first, node.name].compact.join('::')] = true
    when Prism::ConstantPathWriteNode, Prism::ConstantPathOrWriteNode
      path = full_path(node.target)
      @constants[absolute(path, scopes)] = true if path
    when Prism::ConstantTargetNode
      @constants[[scopes.first, node.name].compact.join('::')] = true
    when Prism::DefNode
      return  # (a method body defines no constant)
    end
    node.compact_child_nodes.each { |c| collect(c, scopes) }
  end

  # the class and module bodies around a line of a file, innermost first
  def nesting(file, line)
    @nesting[file] ||= [].tap { |spans| file && File.file?(file) && collect_spans(Prism.parse_file(file).value, [], spans) }
    @nesting[file].select { |from, to, _| line.between?(from, to) }.sort_by { |from, to, _| to - from }.map(&:last)
  end

  def collect_spans(node, scopes, spans)
    if (node.is_a?(Prism::ClassNode) || node.is_a?(Prism::ModuleNode)) && (path = full_path(node.constant_path))
      name = absolute(path, scopes)
      spans << [node.location.start_line, node.location.end_line, name]
      scopes = [name, *scopes]
    end
    node.compact_child_nodes.each { |c| collect_spans(c, scopes, spans) }
  end

  def resolve(const, scopes)
    owner = scopes.compact.find { |s| @constants.key?("#{s}::#{const}") }
    owner ||= @ancestors.fetch(scopes.first, []).find { |a| a != 'Object' && @constants.key?("#{a}::#{const}") }
    owner && "::#{owner}::#{const}"
  end

  # as resolve, for a class without a name: its own constants, the scopes around the call, its ancestors
  def resolve_anonymous(const, scopes)
    raise Unsupported, 'reads a constant of an anonymous class' if @anonymous['constants'].include?(const.to_s)

    resolve(const, [nil, *scopes]) || @anonymous['ancestors'].find { |a| a != 'Object' && @constants.key?("#{a}::#{const}") }&.then { |a| "::#{a}::#{const}" }
  end

  def define_visit(node, own, around, edits)
    case node
    when Prism::SourceLineNode, Prism::SourceFileNode then raise Unsupported, 'reads its file or line'
    when Prism::ClassNode, Prism::ModuleNode
      path = full_path(node.constant_path) or raise Unsupported, 'defines a class of a computed scope'
      define_visit(node.superclass, own, around, edits) if node.is_a?(Prism::ClassNode) && node.superclass
      define_visit(node.constant_path.parent, own, around, edits) if node.constant_path.is_a?(Prism::ConstantPathNode) && node.constant_path.parent
      define_visit(node.body, [absolute(path, own), *own], around, edits) if node.body
      return
    when Prism::ConstantReadNode
      owner = around.find { |s| @constants.key?("#{s}::#{node.name}") } unless own.any? { |s| @constants.key?("#{s}::#{node.name}") }
      edits << [node.location.start_offset, node.location.end_offset, "::#{owner}::#{node.name}"] if owner
    end
    node.compact_child_nodes.each { |c| define_visit(c, own, around, edits) }
  end

  def visit(node, name, scopes, edits)
    loc = node.location
    case node
    when Prism::ClassNode, Prism::ModuleNode then raise Unsupported, 'defines a class or module'
    when Prism::ConstantWriteNode, Prism::ConstantOrWriteNode, Prism::ConstantAndWriteNode, Prism::ConstantOperatorWriteNode,
         Prism::ConstantPathWriteNode, Prism::ConstantTargetNode
      raise Unsupported, 'assigns a constant'
    when Prism::SourceLineNode, Prism::SourceFileNode then raise Unsupported, 'reads its file or line'
    when Prism::ConstantReadNode
      full = name || !@anonymous ? resolve(node.name, name ? scopes : [nil, *scopes]) : resolve_anonymous(node.name, scopes)
      raise Unsupported, "reads a constant an anonymous class may inherit" if full.nil? && name.nil? && !@anonymous && @nested.key?(node.name.to_s)

      edits << [loc.start_offset, loc.end_offset, full] if full
    when Prism::ClassVariableReadNode
      raise Unsupported, 'a class variable of an anonymous class' if name.nil?

      edits << [loc.start_offset, loc.end_offset, "::#{name}.class_variable_get(:#{node.name})"]
    when Prism::ClassVariableWriteNode
      raise Unsupported, 'a class variable of an anonymous class' if name.nil?

      value = node.value.location
      edits << [loc.start_offset, value.start_offset, "::#{name}.class_variable_set(:#{node.name}, ("]
      edits << [value.end_offset, value.end_offset, '))']
    when Prism::ClassVariableOrWriteNode, Prism::ClassVariableAndWriteNode, Prism::ClassVariableOperatorWriteNode,
         Prism::ClassVariableTargetNode
      raise Unsupported, 'assigns a class variable with an operator'
    end
    node.compact_child_nodes.each { |c| visit(c, name, scopes, edits) }
  end
end
