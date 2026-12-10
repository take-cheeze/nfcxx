# frozen_string_literal: true
# `require 'prism'` of the native mrbc_rb (docs/notes/mrbc-rb-native.md). It is loaded after the gem's node.rb, node_ext.rb,
# parse_result.rb and serialize.rb (as prism_ruby.rb trims them) and before mrbc_rb's own files, in one closed program.
#
# Prism's C parser is linked into the executable (prism_native.c): PrismNative.prism_serialize_parse and
# prism_serialize_lex run pm_serialize_parse and pm_serialize_lex, which give the parse as bytes, and the gem's own
# Serialize turns those into the node objects, as the gem's FFI backend (lib/prism/ffi.rb) does. This file defines
# Prism.parse and Prism.lex over them, with the options mrbc_rb passes (filepath:, line:, scopes:), and the few methods
# prism_ruby.rb removed, in a form the mrbbc lowering takes, with the same results.

# ObjectSpace::WeakMap as mrbc_rb uses it (NIL_HEREDOCS: a flag per node, by identity). The runtime has no weak references;
# the map keeps its keys alive, which only matters for memory, and a compile holds its nodes anyway.
module ObjectSpace
  class WeakMap
    def initialize
      @map = {}.compare_by_identity
    end

    def [](key)
      @map[key]
    end

    def []=(key, value)
      @map[key] = value
    end

    def key?(key)
      @map.key?(key)
    end
  end
end

module Prism
  BACKEND = :MRBBC

  # The singleton methods mrbc_rb gives a node (Compiler::FOR_SHIFT: a local variable node's `depth`, redefined for the
  # body of a `for`) as a table of the node: define_singleton_method, singleton_methods and singleton_class.remove_method
  # read and write it, and the depth readers below consult it, so a node answers as one with the singleton method would.
  class Node
    def define_singleton_method(name, &body)
      (@__singletons ||= {})[name] = body
      name
    end

    def singleton_methods
      @__singletons ? @__singletons.keys : []
    end

    def singleton_class
      SingletonMethods.new(self)
    end

    def __remove_singleton(name)
      @__singletons&.delete(name)
    end

    def __singleton(name)
      @__singletons && @__singletons[name]
    end
  end

  # what Node#singleton_class gives: remove_method takes a singleton method out of the node's table
  class SingletonMethods
    def initialize(node)
      @node = node
    end

    def remove_method(*names)
      names.each { |name| @node.__remove_singleton(name) }
      self
    end
  end

  # the depth readers of the local variable nodes (node.rb's attr_reader), with the singleton depth first
  class LocalVariableReadNode
    def depth
      body = __singleton(:depth)
      body ? body.call : @depth
    end
  end

  class LocalVariableWriteNode
    def depth
      body = __singleton(:depth)
      body ? body.call : @depth
    end
  end

  class LocalVariableTargetNode
    def depth
      body = __singleton(:depth)
      body ? body.call : @depth
    end
  end

  class LocalVariableOperatorWriteNode
    def depth
      body = __singleton(:depth)
      body ? body.call : @depth
    end
  end

  class LocalVariableOrWriteNode
    def depth
      body = __singleton(:depth)
      body ? body.call : @depth
    end
  end

  class LocalVariableAndWriteNode
    def depth
      body = __singleton(:depth)
      body ? body.call : @depth
    end
  end

  # Prism.parse(source, filepath:, line:, scopes:) as ffi.rb's parse_common: the serialized parse, loaded by Serialize.
  def self.parse(code, filepath: nil, line: 1, scopes: nil)
    serialized = PrismNative.prism_serialize_parse(code, filepath, line, scopes)
    Serialize.load_parse(code, serialized, false)
  end

  # Prism.lex(source) as ffi.rb's lex_common.
  def self.lex(code, filepath: nil, line: 1, scopes: nil)
    serialized = PrismNative.prism_serialize_lex(code, filepath, line, scopes)
    Serialize.load_lex(code, serialized, false)
  end

  class Source
    private

    # Source#find_line without Array#bsearch_index: the index of the last line offset at or before byte_offset.
    def find_line(byte_offset)
      lo = 0
      hi = offsets.length
      while lo < hi
        mid = (lo + hi) / 2
        if offsets[mid] > byte_offset
          hi = mid
        else
          lo = mid + 1
        end
      end
      lo - 1
    end
  end

  module Serialize
    class ConstantPool
      # ConstantPool#get without String#unpack1's offset: keyword
      def get(index, encoding)
        @pool[index] ||=
          begin
            offset = @base + index * 8
            start = @serialized.byteslice(offset, 4).unpack1("L")
            length = @serialized.byteslice(offset + 4, 4).unpack1("L")

            if start.nobits?(1 << 31)
              @input.byteslice(start, length).force_encoding(encoding).to_sym
            else
              @serialized.byteslice(start & ((1 << 31) - 1), length).force_encoding(encoding).to_sym
            end
          end
      end
    end
  end
end
