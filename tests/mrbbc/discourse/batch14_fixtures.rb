# Fixtures for tests/bc2cpp/mrbbc_discourse_batch14.rb: what the pinned validators, BotUser, ThemeResolver, JsonApiKit::Path,
# GroupSelfMembership, Unread and RateLimiters::HealthCheck call outside themselves.
class Object
  def blank? = false
  def present? = !blank?
  def try(name) = respond_to?(name) ? public_send(name) : nil
end

module I18n
  def self.t(key, **options) = options.empty? ? "t(#{key})" : "t(#{key} #{options.to_a.map { |k, v| "#{k}=#{v}" }.join(',')})"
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

module SiteSetting
  @values = { admin_len: 12, min_len: 8, block_common: true, unique: 4, theme: 7 }

  def self.min_admin_password_length = @values[:admin_len]
  def self.min_password_length = @values[:min_len]
  def self.block_common_passwords = @values[:block_common]
  def self.password_unique_characters = @values[:unique]
  def self.default_theme_id = @values[:theme]
  def self.set(name, value) = @values[name] = value
end

module CommonPasswords
  def self.common_password?(value) = value == 'password1234'
end

module Developer
  def self.configured_email?(email) = email.to_s.end_with?('@dev.example')
end

class PluginStore
  DATA = {}

  def initialize(namespace) = @namespace = namespace
  def set(key, value) = DATA["#{@namespace}/#{key}"] = value
end

class PluginStoreRow
  @rows = []

  class << self
    attr_accessor :rows

    def where(key:, type_name:)
      @filter = [key, type_name]
      Scope.new(rows)
    end
  end

  class Scope
    def initialize(rows) = @rows = rows
    def pluck(_column) = @rows
  end
end

class User
  @minimum = -1
  class << self
    attr_accessor :minimum_id
    def minimum(_column) = minimum_id
  end
end

module DistributedMutex
  def self.synchronize(_key) = yield
end

module Discourse
  class InvalidAccess < StandardError; end
  class NotLoggedIn < StandardError; end

  def self.os_hostname = 'host1'
end

class Integer
  def minute = self * 60
end

class RateLimiter
  LOG = []

  def initialize(user, key, max, period) = @args = [user.id, key, max, period]
  def performed! = LOG << @args
end

class GroupManager
  def initialize(group) = @group = group

  def add(ids)
    @group.members.concat(ids)
    ids
  end
end

class GroupActionLogger
  LOG = []

  def initialize(user, group) = (@user = user) && (@group = group)
  def bulk_log_add_users_to_group(ids) = LOG << [:added, @user.id, ids]
  def log_remove_user_from_group(user) = LOG << [:removed, user.id]
end

class TopicUser
  def self.notification_levels = { muted: 0, regular: 1, tracking: 2, watching: 3 }
end

module RequestTracker
  module RateLimiters; end
end

class String
  def underscore = gsub(/([a-z])([A-Z])/, '\1_\2').downcase.gsub('::', '/')
end
