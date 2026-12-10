# frozen_string_literal: true

# The Discourse and library services the pinned lib/wizard/field.rb, navigation_destination.rb, discourse_event.rb,
# configurable_urls.rb, onebox/movie.rb, email_backup_token.rb, i18n/i18n_interpolation_keys_finder.rb, route_format.rb,
# second_factor/bad_challenge.rb and acl/mixed_target_error.rb read, loaded by both the CRuby reference and the native build
# of tests/bc2cpp/mrbbc_discourse_app.rb. ActiveSupport's presence comes from active_support_prelude.rb.

# I18n.t marks the key, the locale and the options (there are no translations); I18n.config.interpolation_patterns are the
# i18n gem's DEFAULT_INTERPOLATION_PATTERNS (lib/i18n/interpolate/ruby.rb, 1.15).
module I18n
  class Config
    def interpolation_patterns
      [/%%/, /%\{([\w|]+)\}/, /%<(\w+)>([^\d]*?\d*\.?\d*[bBdiouxXeEfgGcps])/]
    end
  end

  def self.config = Config.new

  def self.t(key, **options)
    return "T(#{key})" if options.empty?

    "T(#{key} #{options.map { |k, v| "#{k}=#{v}" }.join(' ')})"
  end
end

# SiteSetting.faq_url, assigned by the entry
module SiteSetting
  @values = {}

  def self.set(name, value)
    @values[name] = value
  end

  def self.faq_url = @values.fetch(:faq_url)
end

# Discourse: the base URL and path, the policy URLs, a Redis of one Hash, and the warning and deprecation logs, kept for the
# entry to print
module Discourse
  class Redis
    def initialize = @data = {}
    def setex(key, ttl, value) = @data[key] = "#{value} ttl=#{ttl}"
    def get(key) = @data[key]
    def del(key) = @data.delete(key) ? 1 : 0
  end

  @log = []

  def self.base_url = 'https://forum.example.com'
  def self.base_path = '/forum'
  def self.tos_url = 'https://example.com/tos'
  def self.privacy_policy_url = nil
  def self.redis = @redis ||= Redis.new
  def self.log = @log
  def self.warn_exception(error, message:) = @log << "warn #{error.class}: #{error.message} (#{message})"

  def self.deprecate(text, since:, drop_from:, output_in_test:)
    @log << "deprecated #{text} since=#{since} drop_from=#{drop_from} test=#{output_in_test}"
  end
end

# SecureRandom.hex: a counter's tokens, so the reference and the native run agree
module SecureRandom
  @n = 0

  def self.hex = format('%032x', @n += 1)
end

# ActiveSupport's Integer#day as the seconds of that many days (Duration#to_i's value)
class Integer
  def day = self * 86_400
end

# the SecondFactor namespace bad_challenge.rb's class lives in (lib/second_factor.rb's module)
module SecondFactor
end
