# frozen_string_literal: true

# The names of an evaluated string, spelled out for its compiled unit (scripts/mrbbc-eval-units.rb manifest).
#
# class_eval of a String runs it with the class as the scope of its constants and class variables; a unit is a block at the
# top level, whose scope is Object. ConstantScope collects the constants the world's sources define (class, module and
# constant assignments, with the names around them) and rewrites a string: a constant found in the class, in the scopes
# around the class_eval call, or in the class's ancestors becomes its full name (`FROZEN_EMPTY_ARRAY` to
# `::ActiveRecord::QueryMethods::FROZEN_EMPTY_ARRAY`), and `@@x` becomes class_variable_get or class_variable_set of the class. A
# name found in none of them is left as it is: the unit's scope finds a top-level constant, and raises NameError for the rest.
require 'prism'

class ConstantScope
  # a string that a unit cannot run as its class would (it defines a constant or a class): the reason
  class Unsupported < StandardError; end

  # files: the world's sources; ancestors: {class name => [ancestor names]}, of the boot
  def initialize(files, ancestors)
    @ancestors = ancestors
    @constants = {}
    @nesting = {}
    ancestors.each_key { |name| @constants[name] = true }
    files.each { |f| collect(Prism.parse_file(f).value, []) }
  end

  # The string as the body of a block at the top level. name: the class; file, line: the class_eval call
  def rewrite(code, name, file, line)
    scopes = [name, *nesting(file, line)].uniq
    edits = []
    visit(Prism.parse(code).value, name, scopes, edits)
    out = code.b
    edits.sort_by { |from, _, _| -from }.each { |from, to, text| out[from...to] = text.b }
    out.force_encoding(code.encoding)
  end

  private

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
    owner = scopes.find { |s| @constants.key?("#{s}::#{const}") }
    owner ||= @ancestors.fetch(scopes.first, []).find { |a| a != 'Object' && @constants.key?("#{a}::#{const}") }
    owner && "::#{owner}::#{const}"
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
      full = resolve(node.name, scopes)
      edits << [loc.start_offset, loc.end_offset, full] if full
    when Prism::ClassVariableReadNode
      edits << [loc.start_offset, loc.end_offset, "::#{name}.class_variable_get(:#{node.name})"]
    when Prism::ClassVariableWriteNode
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
