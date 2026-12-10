# Fixtures for tests/bc2cpp/mrbbc_discourse_app_more.rb: what the pinned FallbackLocaleList, EnforceHostname,
# TrackViewSessionIdInjector, Compression::Pipeline, SiteSettings::HiddenProvider, DiscourseMcp::OutputSchema,
# Onebox::Mixins::GithubBody, GroupLookup, NestedReplies.walk_ancestors, DiskSpace, EnsureMagic and Pbkdf2 call outside
# themselves. Each stand-in keeps what it is given, so the entry can print it.
module LocaleSiteSetting
  FALLBACKS = { pt_BR: :pt, zh_TW: :zh_CN, en_GB: :en, de_AT: :de }.freeze

  def self.fallback_locale(locale) = FALLBACKS[locale]
end

module Rack
  HTTP_HOST = 'HTTP_HOST'

  class Request
    HTTP_X_FORWARDED_HOST = 'HTTP_X_FORWARDED_HOST'
  end
end

module RailsMultisite
  class ConnectionManagement
    def self.current_db_hostnames = %w[forum.example.com alt.example.com]
  end
end

module Discourse
  class InvalidAccess < StandardError; end

  class Store
    attr_accessor :external

    def external? = external
    def upload_path = 'uploads/default'
  end

  module Utils
    def self.commands = @commands ||= []

    def self.execute_command(*args)
      commands << args.join(' ')
      case args[0]
      when 'df' then "Filesystem 1024-blocks Used Available Capacity Mounted on\n/dev/sda1 1000 400 600 40% /\n"
      when 'du' then "2048\t#{args.last}\n"
      end
    end
  end

  def self.current_hostname_with_port = 'forum.example.com:3000'
  def self.store = @store ||= Store.new
end

module SecureRandom
  def self.alphanumeric(n) = 'abcdefghijklmnopqrstuvwxyz'[0, n]
end

module Middleware
  class RequestTracker
    MAX_SESSION_ID_LENGTH = 12
  end
end

module FileUtils
  def self.removed = @removed ||= []
  def self.rm_rf(path) = removed << path
end

module Compression
  class Strategy; end

  class Fake < Strategy
    attr_reader :extension

    def initialize(extension) = @extension = extension
    def compress(path, target_name) = "#{path}/#{target_name}#{extension}"
    def decompress(dest_path, file, max_size) = "#{dest_path}/#{file.split('/').last.delete_suffix(extension)}<=#{max_size}"
  end
end

module UpcomingChanges
  def self.hidden = @hidden

  def self.hidden=(value)
    @hidden = value
  end

  def self.settings_hidden_while_enabled = @hidden
end

module DiscoursePluginRegistry
  def self.apply_modifier(name, value) = [name, value.to_a.sort]
end

module Onebox
  module Engine
    def engine? = true
  end
end

class Group
  NAMES = { 1 => 'admins', 2 => 'moderators', 3 => 'staff', 10 => 'trust_level_0' }.freeze

  class Relation
    def initialize(ids) = @ids = ids
    def pluck(*columns) = @ids.select { |id| NAMES.key?(id) }.map { |id| [id, NAMES[id]] }
  end

  def self.queries = @queries ||= []

  def self.where(id:)
    queries << id
    Relation.new(id)
  end
end

module DB
  def self.query(sql, **params) = [sql.lines.size, sql.lines.grep(/deleted_at IS NULL|!= 1/).map(&:strip), params]
end

class Upload
  def self.sum(column) = column == :filesize ? 1500 : 0
end

class OptimizedImage
  def self.sum(_column) = '250'
end

module Rails
  class Root
    def join(path) = "/var/www/discourse/#{path}"
  end

  def self.root = Root.new
end

module OpenSSL
  module KDF
    def self.pbkdf2_hmac(password, salt:, iterations:, length:, hash:)
      "#{password}|#{salt}|#{iterations}|#{hash}"[0, length]
    end
  end
end
