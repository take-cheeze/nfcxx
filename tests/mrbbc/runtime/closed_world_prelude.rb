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
