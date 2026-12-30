# frozen_string_literal: true

# What a closed program may do in the block of ThreadRactor.new (docs/notes/mrbbc-thread-ractor.md): a thread that reads the
# variables of the frames its block was made in, beside the thread that made it. Unlike a Ractor's block (ractor_check.rb) it
# may read them. What the build refuses are the two ways such a variable changes under a thread that reads it:
# - the block assigns an outer local variable, or a global one;
# - the block reads a variable that the loop around ThreadRactor.new assigns: `while`, `until` and `for` make no scope, so
#   every thread started in the loop reads the one variable, which the next turn changes. (A block per turn, as `times` and
#   `each` give, has its own.)
# What a method called from the block does is not checked.
module ThreadRactorCheck
  LOOPS = %w[WhileNode UntilNode ForNode].freeze

  # Aborts, naming each place, when a source has a block the build refuses.
  def self.check!(sources)
    refused = []
    sources.each do |source|
      # (a part of a file is PATH#LINES, scripts/mrbbc-split-requires.rb's)
      path = File.file?(source) ? source : source.sub(/#[^#]*\z/, '')
      next unless File.binread(path).include?('ThreadRactor')

      # (required here: ractor_check.rb says why)
      require 'prism'
      walk(Prism.parse_file(path).value, []) { |node, why| refused << "#{path}:#{node.location.start_line}: #{why}" }
    end
    abort "refused: #{refused.uniq.join("\nrefused: ")}" unless refused.empty?
  end

  def self.kind(node) = node.class.name.split('::').last

  def self.thread_ractor?(node)
    case node
    when Prism::ConstantReadNode then node.name == :ThreadRactor
    when Prism::ConstantPathNode then node.parent.nil? && node.slice == '::ThreadRactor'
    else false
    end
  end

  def self.scope?(node)
    node.is_a?(Prism::BlockNode) || node.is_a?(Prism::LambdaNode) || node.is_a?(Prism::DefNode) || node.is_a?(Prism::ClassNode) ||
      node.is_a?(Prism::ModuleNode) || node.is_a?(Prism::SingletonClassNode)
  end

  def self.local_write?(node)
    name = kind(node)
    name.start_with?('LocalVariable') && name.match?(/Write|Target/)
  end

  # LOOPS: the loops of the scope NODE is in that are around it
  def self.walk(node, loops, &refuse)
    if node.is_a?(Prism::CallNode) && node.name == :new && !node.receiver.nil? && thread_ractor?(node.receiver) &&
       node.block.is_a?(Prism::BlockNode)
      reads = []
      inside(node.block, 0, reads, &refuse)
      loops.each do |l|
        (reads & writes_of(l, 0)).each do |name|
          refuse.call(node, "the block of ThreadRactor.new reads #{name}, which the loop around it assigns: every thread " \
                            'started there reads the one variable (start it from a block of its own: times, each)')
        end
      end
    end
    inner = scope?(node) ? [] : (LOOPS.include?(kind(node)) ? loops + [node] : loops)
    node.compact_child_nodes.each { |child| walk(child, inner, &refuse) }
  end

  # The body of a ThreadRactor's block, DEPTH blocks inside it: READS gets the variables of the scope around the block that
  # it reads.
  def self.inside(node, depth, reads, &refuse)
    name = kind(node)
    if name.start_with?('LocalVariable') && node.depth > depth
      if local_write?(node)
        refuse.call(node, "the block of ThreadRactor.new assigns the outer local variable #{node.name}, which other threads read")
      elsif node.depth == depth + 1
        reads << node.name
      end
    elsif name.start_with?('GlobalVariable') && name.match?(/Write|Target/)
      refuse.call(node, "a ThreadRactor cannot set the global variable #{node.name}")
    end
    return if node.is_a?(Prism::DefNode) || node.is_a?(Prism::ClassNode) || node.is_a?(Prism::ModuleNode)

    node.compact_child_nodes.each do |child|
      inside(child, child.is_a?(Prism::BlockNode) || child.is_a?(Prism::LambdaNode) ? depth + 1 : depth, reads, &refuse)
    end
  end

  # The variables of the loop's own scope that NODE (in the loop, DEPTH blocks inside it) assigns
  def self.writes_of(node, depth)
    names = []
    names << node.name if local_write?(node) && node.depth == depth
    return names if node.is_a?(Prism::DefNode) || node.is_a?(Prism::ClassNode) || node.is_a?(Prism::ModuleNode)

    node.compact_child_nodes.each do |child|
      names.concat(writes_of(child, child.is_a?(Prism::BlockNode) || child.is_a?(Prism::LambdaNode) ? depth + 1 : depth))
    end
    names
  end
end
