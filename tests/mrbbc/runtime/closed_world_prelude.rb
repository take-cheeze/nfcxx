# frozen_string_literal: true

# The closed world's Ruby prelude: the methods of CRuby's core that a closed program (every source compiled in) answers in
# Ruby. It is compiled FIRST (scripts/mrbbc-gem-sources.rb puts it at the head of the source list; --no-prelude leaves it
# out), so a program's own method of the same name can `super` into it (the lowering's native handling of these names does
# not give `super` a method to reach), and so a builtin that is only ever a Ruby one-liner need not be written in C.
# CRuby itself must NOT load this file: its own core has the real methods (scripts/mrbbc-eval-units.rb discover without
# --interp skips it).

class Module
  # nothing is left to load: every source is compiled in, and `require` is a no-op, so an autoload never has a file to
  # fetch. ActiveSupport::Autoload#autoload calls `super` into this one.
  def autoload(_name, _path) = nil

  def autoload?(_name, _inherit = true) = nil
end

class Object
  # Kernel#autoload (a plain `autoload :A, 'a'` at the top level or in a method) is private
  private def autoload(_name, _path) = nil

  private def autoload?(_name, _inherit = true) = nil
end

# rbconfig.rb is the host's (generated at the CRuby build), so no source list holds it; ActiveSupport reads
# RbConfig::CONFIG["libdir"] at load time (Deprecation::Reporting). The closed world has no installation: these are the
# keys a library reads, with the values of a Linux host.
module RbConfig
  CONFIG = {
    "host_os" => "linux", "target_os" => "linux", "arch" => "x86_64-linux", "ruby_version" => "3.4.0", "MAJOR" => "3",
    "MINOR" => "4", "TEENY" => "0", "libdir" => "/usr/local/lib", "bindir" => "/usr/local/bin", "EXEEXT" => "",
    "ruby_install_name" => "ruby", "RUBY_INSTALL_NAME" => "ruby", "DLEXT" => "so"
  }.freeze

  def self.ruby = File.join(CONFIG["bindir"], CONFIG["ruby_install_name"] + CONFIG["EXEEXT"])
end

# ObjectSpace::WeakMap (ActiveSupport::DescendantsTracker::WeakSet < it): the closed world's objects live as long as the
# program (the collector keeps the map's keys), so a map that holds its keys by identity is the same to a program that
# never lets a key go. Not a collector-aware weak table.
module ObjectSpace
  class WeakMap
    include Enumerable

    def initialize = @map = {}.compare_by_identity

    def []=(key, value)
      @map[key] = value
    end

    def [](key) = @map[key]

    def key?(key) = @map.key?(key)
    alias_method :include?, :key?
    alias_method :member?, :key?

    def delete(key)
      return @map.delete(key) if @map.key?(key)
      block_given? ? yield(key) : nil
    end

    def keys = @map.keys
    def values = @map.values
    def size = @map.size
    alias_method :length, :size

    def each(&block)
      return to_enum(:each) unless block
      @map.each(&block)
      self
    end
    alias_method :each_pair, :each

    def each_key(&block)
      @map.each_key(&block)
      self
    end

    def each_value(&block)
      @map.each_value(&block)
      self
    end

    def inspect = "#<#{self.class}:0x0 size=#{size}>"
  end
end

# psych.so's classes (the C part of Psych, over libyaml): psych's Ruby files name them at load (Psych::Parser::ANY in
# nodes/stream.rb, `class Emitter < Psych::Handler`, the visitors' bases) and psych.rb reads LIBYAML_VERSION. Nothing at load
# parses or dumps a document, so the classes exist and the entry points that need libyaml raise NotImplementedError (the
# closed world has no libyaml; a program that loads YAML needs the extension linked: docs/notes/discourse-closed-world-audit.md).
module Psych
  LIBYAML_VERSION = "0.2.5"

  def self.libyaml_version = [0, 2, 5]

  class Handler
  end

  class Parser
    ANY = 0
    UTF8 = 1
    UTF16LE = 2
    UTF16BE = 3

    def _native_parse(_handler, _yaml, _path)
      raise NotImplementedError, "Psych::Parser#parse needs libyaml, which the closed world does not link"
    end

    def mark = raise(NotImplementedError, "Psych::Parser#mark needs libyaml")
  end

  class Emitter < Handler
    def initialize(_io, _options = nil)
      raise NotImplementedError, "Psych::Emitter needs libyaml, which the closed world does not link"
    end
  end

  class ClassLoader
    private

    # the C part's path2class: the class or module the path names
    def path2class(path)
      path.to_s.split("::").inject(Object) { |scope, name| scope.const_get(name) }
    end
  end

  module Visitors
    class Visitor
    end

    class ToRuby < Visitor
      private

      def build_exception(klass, message)
        klass.allocate.tap { |e| e.send(:initialize, message) }
      end
    end

    class YAMLTree < Visitor
      private

      def private_iv_get(target, prop)
        target.instance_variable_get(:"@#{prop}")
      end
    end
  end
end
