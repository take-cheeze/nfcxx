# frozen_string_literal: true

require 'prism'

module MrbcRb
  # A part of a source file as an input of its own, FILE#L<first>-<last> (with --mruby41): the file's other lines are read as
  # blank, except the comments that open it (frozen_string_literal), so it keeps the file's name and line numbers. A closed program
  # runs its files one after another, and a file that requires another one in its middle is two parts around it
  # (scripts/discourse-world-sources.rb --split-requires). A class or module that the part begins or ends in is opened again on its
  # own lines, and closed after the part's last line.
  module FilePart
    module_function

    # [file, first line, last line] of FILE#L<first>-<last>, or nil for the name of a file
    def parse(input)
      return if File.file?(input)

      match = /\A(.+)#L(\d+)-(\d+)\z/m.match(input)
      [match[1], match[2].to_i, match[3].to_i] if match
    end

    # [source, name] of an input that is a file or a part of one
    def read(input)
      file, first, last = parse(input)
      return [File.binread(input), input] unless file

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
