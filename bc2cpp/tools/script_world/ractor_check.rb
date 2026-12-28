# frozen_string_literal: true

# What a closed program may do with Ractor (tests/mrbbc/runtime/ractor_prelude.rb, a forked process each). A ractor's block
# sees its arguments only, as CRuby's does: CRuby raises when the block is made or runs, and the build refuses here. So that
# no other name reaches Ractor.new unchecked, the constant is only the receiver of a call, the scope of another constant, or
# the operand of defined?.
module RactorCheck
  # Globals CRuby lets a ractor use (its own standard streams and what a match sets)
  OWN_GLOBALS = %i[$stdin $stdout $stderr $~ $_].freeze

  # Whether SOURCES get the prelude: one of them calls Ractor.new or Ractor::Port.new and none defines a Ractor of its own. Aborts, naming the
  # place, when a use of Ractor is one that the build refuses.
  def self.uses?(sources)
    trees = sources.filter_map do |source|
      # (a part of a file is PATH#LINES, scripts/mrbbc-split-requires.rb's)
      path = File.file?(source) ? source : source.sub(/#[^#]*\z/, '')
      next unless File.binread(path).include?('Ractor')

      # (required here: loading it earlier would activate Ruby's own prism before a caller's bundler/setup asks for another)
      require 'prism'
      [path, Prism.parse_file(path).value]
    end
    return false unless trees.any? { |_, tree| any?(tree) { |node| new_call?(node) } }
    return false if trees.any? { |_, tree| any?(tree) { |node| own_definition?(node) } }

    refused = []
    trees.each { |path, tree| check(tree) { |node, why| refused << "#{path}:#{node.location.start_line}: #{why}" } }
    abort "refused: #{refused.uniq.join("\nrefused: ")}" unless refused.empty?
    true
  end

  def self.any?(node, &test)
    test.call(node) || node.compact_child_nodes.any? { |child| any?(child, &test) }
  end

  def self.ractor?(node)
    case node
    when Prism::ConstantReadNode then node.name == :Ractor
    when Prism::ConstantPathNode then node.parent.nil? && node.slice == '::Ractor'
    else false
    end
  end

  # Ractor.new or Ractor::Port.new
  def self.new_call?(node)
    return false unless node.is_a?(Prism::CallNode) && node.name == :new && !node.receiver.nil?

    ractor?(node.receiver) || node.receiver.slice.delete_prefix('::') == 'Ractor::Port'
  end

  def self.own_definition?(node)
    case node
    when Prism::ClassNode, Prism::ModuleNode then ractor?(node.constant_path)
    when Prism::ConstantWriteNode then node.name == :Ractor
    else false
    end
  end

  def self.check(node, &refuse)
    if ractor?(node)
      refuse.call(node, 'Ractor is only used as Ractor.name, Ractor::Name or defined?(Ractor)')
      return
    end
    children = node.compact_child_nodes
    case node
    when Prism::DefinedNode then return
    when Prism::ConstantPathNode then children = children.reject { |child| ractor?(child) }
    when Prism::CallNode
      if !node.receiver.nil? && ractor?(node.receiver)
        children = children.reject { |child| child.equal?(node.receiver) }
        if node.name == :new
          if node.block.is_a?(Prism::BlockNode)
            isolated(node.block, 0, &refuse)
          else
            refuse.call(node, 'Ractor.new takes a block written at the call')
          end
        end
      end
    end
    children.each { |child| check(child, &refuse) }
  end

  # The body of a ractor's block, DEPTH blocks inside it
  def self.isolated(node, depth, &refuse)
    name = node.class.name.split('::').last
    case
    when name.start_with?('LocalVariable') && node.depth > depth
      refuse.call(node, "a ractor's block cannot use the outer local variable #{node.name}: give it to Ractor.new")
    when name.start_with?('GlobalVariable') && !OWN_GLOBALS.include?(node.name)
      refuse.call(node, "a ractor cannot use the global variable #{node.name}")
    when name.start_with?('InstanceVariable', 'ClassVariable')
      refuse.call(node, "a ractor's block cannot use #{node.name}")
    when name.start_with?('Constant') && name.match?(/Write|Target/)
      refuse.call(node, 'a ractor cannot set a constant')
    end
    return if node.is_a?(Prism::DefNode) || node.is_a?(Prism::ClassNode) || node.is_a?(Prism::ModuleNode)

    node.compact_child_nodes.each do |child|
      isolated(child, child.is_a?(Prism::BlockNode) || child.is_a?(Prism::LambdaNode) ? depth + 1 : depth, &refuse)
    end
  end
end
