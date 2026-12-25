# frozen_string_literal: true

require 'prism'

module MrbcRb
  # A part of a source file as an input of its own, FILE#L<first>-<last> (with --mruby41): the file's other lines are read as
  # blank, except the comments that open it (frozen_string_literal), so it keeps the file's name and line numbers. A closed program
  # runs its files one after another, and a file that requires another one in its middle is two parts around it
  # (scripts/discourse-world-sources.rb --split-requires). A class or module that the part begins or ends in is opened again on its
  # own lines, and closed after the part's last line.
  #
  # FILE#D is a file that runs when the program requires it, not at its place among the inputs: a file that an evaluated string
  # loads in its middle (a Discourse plugin.rb and the engine it requires, which reads the plugin's constants). Its body is a lambda
  # in MRBBC_DEFERRED_FILES (the closed world's prelude), which the runtime's require of its path calls, once.
  module FilePart
    module_function

    # The text of a file whose require_relative names the whole path, as require does: the lambda's file is not the caller's place
    def absolute_requires(source, dir, name = 'require')
      edits = []
      find = lambda do |node|
        if node.is_a?(Prism::CallNode) && node.name == :require_relative && node.receiver.nil? && node.arguments
          at = node.arguments.location
          edits << [node.message_loc.start_offset, node.message_loc.end_offset, name]
          edits << [at.start_offset, at.start_offset, 'File.expand_path('] << [at.end_offset, at.end_offset, ", #{dir.dump})"]
        end
        node.compact_child_nodes.each(&find)
      end
      find.call(Prism.parse(source).value)
      out = source.b
      edits.sort_by.with_index { |(from, _), i| [-from, -i] }.each { |from, to, text| out[from...to] = text.b }
      out.force_encoding(source.encoding)
    end

    # [source, name] of FILE#D, its lines where they were
    def deferred(file)
      source = without_data(absolute_requires(File.binread(file), File.dirname(file))).b
      source << "\n" unless source.end_with?("\n")
      first = Prism.parse(source).value.statements.body.first
      return ["#{source}MRBBC_DEFERRED_FILES[#{file.b.dump}] = lambda { }\n", file] unless first # (nothing to run, but a file to require)

      source[first.location.start_offset - first.location.start_line_slice.bytesize, 0] = "MRBBC_DEFERRED_FILES[#{file.b.dump}] = lambda { "
      ["#{source}}\n", file]
    end

    # [file, first line, last line] of FILE#L<first>-<last>, [file, nil, nil] of FILE#D, or nil for the name of a file
    def parse(input)
      return if File.file?(input)
      return [input.delete_suffix('#D'), nil, nil] if input.end_with?('#D')

      match = /\A(.+)#L(\d+)-(\d+)\z/m.match(input)
      [match[1], match[2].to_i, match[3].to_i] if match
    end

    # [source, name] of each input of a program. A `return` of a file's top level ends that file and not the program, so in a file
    # that others follow it leaves a loop that runs once around the file's statements; and `__END__` ends the file (mrbc's lexer ends
    # the program there).
    def read_all(inputs)
      sources = inputs.map { |input| read(input) }
      # a require_relative of a file that waits finds it by its whole path (in a file that runs, a path that the program computes)
      if inputs.any? { |input| input.end_with?('#D') }
        sources.zip(inputs).each do |pair, input|
          next if input.end_with?('#D') || !pair[0].b.include?('require_relative')

          pair[0] = absolute_requires(pair[0], File.dirname(File.expand_path(pair[1])), 'require_relative')
        end
      end
      sources[0...-1].zip(inputs).each { |pair, input| pair[0] = leave_file(without_data(pair[0]), input) }
      sources
    end

    def without_data(source)
      data = Prism.parse(source).data_loc if source.b.match?(/^__END__\r?$/n)
      data ? source.b[0, data.start_offset].force_encoding(source.encoding) : source
    end

    def leave_file(source, input)
      return source unless source.b.match?(/\breturn\b/n)

      result = Prism.parse(source)
      returns = file_returns(result.value, input)
      return source if returns.empty? || !result.success?
      raise Unsupported, "return at the top level of a part of a file (#{input})" if input.match?(/#L\d+-\d+\z/)

      out = source.b
      out << "\nend while false\nnil\n"
      returns.sort.reverse_each { |at| out[at, 6] = 'break ' }
      out.insert(result.value.statements.body.first.location.start_offset, 'begin; ')
      out.force_encoding(source.encoding)
    end

    # The offsets of the returns that end the file: not those of a method, a lambda or a block
    def file_returns(node, input, found = [], loop: false)
      case node
      when Prism::DefNode, Prism::LambdaNode, Prism::BlockNode, Prism::ClassNode, Prism::ModuleNode, Prism::SingletonClassNode then return found
      when Prism::WhileNode, Prism::UntilNode, Prism::ForNode then loop = true
      when Prism::ReturnNode
        raise Unsupported, "return in a loop at the top level of #{input}" if loop

        found << node.location.start_offset
      end
      node.compact_child_nodes.each { |child| file_returns(child, input, found, loop: loop) }
      found
    end

    # [source, name] of an input that is a file or a part of one
    def read(input)
      file, first, last = parse(input)
      return [File.binread(input), input] unless file
      return deferred(file) unless first

      header = true
      source = File.binread(file)
      opened = classes(Prism.parse(source).value)
      openers = opened.select { |from, _, to| from < first && to >= first }.flat_map { |from, head, _| [*from..head] }
      ends = opened.count { |from, _, to| from <= last && to > last }
      text = source.each_line.with_index(1).map do |line, number|
        header &&= line.match?(/\A\s*(?:#|$)/n)
        next line if header || number.between?(first, last) || openers.include?(number)

        number == last + 1 ? "#{'end;' * ends}\n" : "\n"
      end
      [text.join, file]
    end

    # [first line, last line before the body, last line] of each class and module of a file, those in them included
    def classes(node, found = [])
      if node.is_a?(Prism::ClassNode) || node.is_a?(Prism::ModuleNode)
        head = (node.is_a?(Prism::ClassNode) && node.superclass || node.constant_path).location.end_line
        found << [node.location.start_line, head, node.location.end_line]
      end
      node.compact_child_nodes.each { |child| classes(child, found) } unless node.is_a?(Prism::DefNode)
      found
    end
  end
end
