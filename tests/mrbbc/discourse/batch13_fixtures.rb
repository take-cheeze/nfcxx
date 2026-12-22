# Fixtures for tests/bc2cpp/mrbbc_discourse_batch13.rb: what the pinned validators, DistributedMemoizer, EmbedModeHandler,
# RateLimiter::LimitExceeded and RequestTracker::RateLimiters::Base call outside themselves.
module I18n
  def self.t(key, **options) = options.empty? ? "t(#{key})" : "t(#{key} #{options.to_a.map { |k, v| "#{k}=#{v}" }.join(',')})"
end

class Emoji
  attr_reader :group

  def initialize(group) = @group = group
  def self.allowed = [new('smileys'), new('people'), new('smileys'), new('food')]
end

module ActionView
  module Helpers
    module NumberHelper
      def number_with_delimiter(number) = number.to_s.reverse.scan(/\d{1,3}/).join(',').reverse
    end
  end
end

class Object
  def blank? = false
end

module ActiveModel
  class EachValidator
    attr_reader :options

    def initialize(options = {}) = @options = options
  end
end

class Errors
  attr_reader :list

  def initialize = @list = []
  def add(attribute, message, **options) = @list << [attribute, message, options.to_a]
end

class Record
  attr_reader :errors

  def initialize = @errors = Errors.new
end

module WordWatcher
  @words = %w[darn heck]

  class << self
    attr_writer :words

    def compiled_regexps_for_action(_action) = @words.empty? ? [] : [Regexp.new(@words.join('|'), Regexp::IGNORECASE)]
    def words_for_action_exist?(_action) = !@words.empty?
  end
end

class FixtureRedis
  attr_reader :log

  def initialize = (@data = {}) && (@log = [])

  def get(key) = @data[key]

  def setex(key, seconds, value)
    @log << [:setex, key, seconds]
    @data[key] = value
  end
end

module Discourse
  def self.redis = @redis ||= FixtureRedis.new
end

module DistributedMutex
  LOG = []

  def self.synchronize(key, redis:, validity:)
    LOG << [key, validity]
    yield
  end
end

class Integer
  def minute = self * 60
  def hour = self * 3600
end

module SiteSetting
  @values = { full: false, any: false }

  def self.embed_full_app = @values[:full]
  def self.embed_any_origin? = @values[:any]
  def self.set(name, value) = @values[name] = value
end

module EmbeddableHost
  def self.record_for_url(url) = url == 'https://ok.example/' ? :record : nil
end

class String
  def underscore = gsub(/([a-z])([A-Z])/, '\1_\2').downcase.gsub('::', '/')
end

module RequestTracker
  module RateLimiters; end
end
