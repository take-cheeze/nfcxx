# Fixtures for tests/bc2cpp/mrbbc_discourse_misc.rb: what the pinned JsonApiKit::Page::Limits, JsonApiKit::BadParameter,
# ObjectsSettingValidator, SecondFactor::Actions::ConfirmEmail, Middleware::MissingAvatars and DiskCacheEviction call outside
# themselves: a Base for the second-factor action, Discourse.base_path, I18n.t, a schema validator, Rails.root, and a
# FileUtils.rm_f that removes files with File.delete.
module JsonApiKit
  class BadRequest < Error; end unless const_defined?(:BadRequest)
end

module Discourse
  def self.base_path = '/forum'
end

module I18n
  def self.t(key) = "t(#{key})"
end

module SchemaSettingsObjectValidator
  def self.validate_objects(schema:, objects:)
    objects.each_with_index.flat_map do |object, index|
      schema.reject { |name| object.is_a?(Hash) && object.key?(name) }.map { |name| "#{index}: #{name} is missing" }
    end
  end
end

module SecondFactor
  module Actions
    class Base
      def initialize(guardian, user)
        @current_user = user
        @guardian = guardian
      end
    end
  end
end

# A small JSON.parse for the native build (arrays, objects, strings without escapes, integers, true/false/null); the CRuby
# reference loads the real json first.
unless defined?(JSON)
  module JSON
    class ParserError < StandardError; end

    def self.parse(text)
      @text = text
      @pos = 0
      value = read_value
      skip_space
      raise ParserError, 'unexpected token' unless @pos == @text.length
      value
    end

    def self.skip_space
      @pos += 1 while @pos < @text.length && ' \n\t'.include?(@text[@pos])
    end

    def self.read_value
      skip_space
      char = @text[@pos]
      raise ParserError, 'unexpected end of input' if char.nil?
      if char == '['
        @pos += 1
        list = []
        skip_space
        if @text[@pos] == ']'
          @pos += 1
          return list
        end
        loop do
          list << read_value
          skip_space
          close = @text[@pos]
          @pos += 1
          return list if close == ']'
          raise ParserError, 'expected , or ]' unless close == ','
        end
      elsif char == '{'
        @pos += 1
        hash = {}
        skip_space
        if @text[@pos] == '}'
          @pos += 1
          return hash
        end
        loop do
          key = read_value
          skip_space
          raise ParserError, 'expected :' unless @text[@pos] == ':'
          @pos += 1
          hash[key] = read_value
          skip_space
          close = @text[@pos]
          @pos += 1
          return hash if close == '}'
          raise ParserError, 'expected , or }' unless close == ','
        end
      elsif char == '"'
        stop = @text.index('"', @pos + 1)
        raise ParserError, 'unterminated string' if stop.nil?
        string = @text[(@pos + 1)...stop]
        @pos = stop + 1
        string
      elsif @text[@pos, 4] == 'null'
        @pos += 4
        nil
      elsif @text[@pos, 4] == 'true'
        @pos += 4
        true
      elsif @text[@pos, 5] == 'false'
        @pos += 5
        false
      else
        start = @pos
        @pos += 1 while @pos < @text.length && '-0123456789'.include?(@text[@pos])
        raise ParserError, 'unexpected token' if start == @pos
        @text[start...@pos].to_i
      end
    end
  end
end

class FixturePath
  def initialize(path) = @path = path
  def join(rest) = FixturePath.new("#{@path}/#{rest}")
  def to_s = @path
end

module Rails
  def self.root = FixturePath.new($misc_root)
  def self.public_path = FixturePath.new("#{$misc_root}/public")
end

module FileUtils
  def self.rm_f(list)
    Array(list).each { |path| File.delete(path) if File.exist?(path) }
  end
end
