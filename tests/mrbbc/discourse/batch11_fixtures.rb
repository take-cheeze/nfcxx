# Fixtures for tests/bc2cpp/mrbbc_discourse_batch11.rb: what the pinned Plugin::Metadata calls outside itself: JSON.load_file (the
# official plugin list), Rails.root and ActiveSupport's String#truncate.
unless defined?(JSON)
  module JSON; end
end

module JSON
  def self.load_file(_path) = %w[discourse-solved discourse-poll]
end

module Rails
  Path = Struct.new(:text) do
    def join(rest) = Path.new("#{text}/#{rest}")
    def to_s = text
  end

  def self.root = Path.new('/app')
end

class String
  def truncate(length)
    size > length ? "#{self[0, length - 3]}..." : self
  end
end

# ---- what Auth::Result calls outside itself ----
class String
  def ends_with?(suffix) = end_with?(suffix)
end

class Object
  def in?(list) = list.include?(self)
end

class Hash
  def with_indifferent_access = IndifferentHash.new(self)
end

class IndifferentHash
  def initialize(hash)
    @hash = {}
    hash.each { |key, value| @hash[key.to_s] = value }
  end

  def [](key) = @hash[key.to_s]
end

module ActiveRecord
  class RecordNotUnique < StandardError; end
end

module Email
  def self.downcase(address) = address.downcase
end

module SiteSetting
  @values = {}
  def self.set(name, value) = @values[name] = value
  def self.auth_overrides_username? = @values[:username]
  def self.auth_overrides_username = @values[:username]
  def self.auth_overrides_email = @values[:email]
  def self.auth_overrides_name = @values[:name]
  def self.enable_names? = @values[:names]
  def self.use_name_for_username_suggestions = @values[:suggest_name]
  def self.use_email_for_username_and_name_suggestions = @values[:suggest_email]
end

class FakeUser
  attr_accessor :username, :username_in_database, :email, :name, :custom_fields, :updated, :saved, :suspended, :new_record
  attr_reader :id, :trust_level

  def initialize
    @id = 7
    @trust_level = 2
    @username = 'old'
    @username_in_database = 'dbname'
    @email = 'old@x.invalid'
    @name = 'Old'
    @custom_fields = {}
  end

  def new_record? = !!@new_record
  def suspended? = !!@suspended
  def suspended_message = 'banned'
  def update(values) = (@updated = values.to_a)
  def save_custom_fields = (@saved = true)
end

class User
  def self.suggest_name(source) = "Suggested #{source}"
  def self.where(staged:) = StagedScope.new

  class StagedScope
    def find_by_email(address) = address == 'staged@x.org' ? Staged.new('staged_user') : nil
  end

  Staged = Struct.new(:username)
end

module UsernameChanger
  def self.override(user, name)
    user.username = name
    true
  end
end

module UserNameSuggester
  def self.fix_username(name) = name.to_s.gsub(' ', '_')

  def self.suggest(*inputs, current_username:, allow_generic_fallback:)
    "#{inputs.compact.join('+')}/#{current_username}/#{allow_generic_fallback}"
  end
end

class AssociatedGroup
  LOG = []
  @failures = 0

  Record = Struct.new(:id)

  class << self
    attr_accessor :failures

    def find_or_create_by(name:, provider_id:, provider_name:)
      if failures > 0
        self.failures -= 1
        raise ActiveRecord::RecordNotUnique
      end
      LOG << [name, provider_id, provider_name]
      Record.new(provider_id)
    end

    def where(id:) = Updater.new(id)
  end

  class Updater
    def initialize(ids) = @ids = ids
    def update_all(sql) = LOG << [@ids, sql]
  end
end

module Group
  LOG = []
  def self.user_trust_level_change!(id, level) = LOG << [id, level]
end

module Discourse
  Authenticator = Struct.new(:name, :provides) do
    def provides_groups? = provides
  end

  def self.enabled_authenticators = [Authenticator.new('google', false), Authenticator.new('oidc', true)]
end

module Auth; end
