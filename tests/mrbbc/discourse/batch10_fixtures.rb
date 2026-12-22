# Fixtures for tests/bc2cpp/mrbbc_discourse_batch10.rb: what the pinned FinalDestination::Connector, TopicRetriever,
# JsonApiKit::VersionChange::Declarations and JsonApiKit::Resource call outside themselves: Socket constants and Addrinfo.ip, a
# redis, EmbeddableHost, TopicEmbed, User, SiteSetting and Discourse.system_user, the declaration classes the version change
# builds, and the Resource's included modules and Edition.
unless defined?(Socket)
  module Socket
    AF_INET = 2
    AF_INET6 = 10
  end
end

class Addrinfo
  attr_reader :afamily

  def initialize(afamily) = @afamily = afamily
  def self.ip(address) = new(address.include?(':') ? Socket::AF_INET6 : Socket::AF_INET)
end

class FixtureRedis
  attr_reader :log

  def initialize = (@keys = {}) && @log = []

  def setnx(key, value)
    return false if @keys.key?(key)
    @keys[key] = value
    @log << [:setnx, key]
    true
  end

  def expire(key, seconds) = @log << [:expire, key, seconds]
  def clear = @keys.clear
end

module Discourse
  User = Struct.new(:username)

  def self.redis = @redis ||= FixtureRedis.new
  def self.system_user = User.new('system')
end

module EmbeddableHost
  def self.url_allowed?(url) = url.start_with?('https://ok.')
end

module TopicEmbed
  LOG = []
  def self.topic_id_for_embed(url) = url.end_with?('/known') ? 1 : nil
  def self.import_remote(url, user:) = LOG << [url, user]
end

class User
  def self.find_by(username_lower:) = "user:#{username_lower}"
end

module SiteSetting
  @values = { embed_by: '', contact: '' }

  def self.embed_by_username = @values[:embed_by]
  def self.site_contact_username = @values[:contact]
  def self.set(name, value) = @values[name] = value
end

module JsonApiKit
  module Name
    module Sort; end
    module Filter; end
    module Relationship; end
    module Field; end
  end

  module Declaration
    class Base
      def initialize(*args, **options)
        @args = [self.class.name.split('::').last, *args.map { |a| a.is_a?(Array) ? a.map(&:name) : a }, options.to_a]
      end

      def transformations = [@args]
    end

    class RenamedAttribute < Base; end
    class MergedAttributes < Base; end
    class SplitAttribute < Base; end
    class RenamedName < Base; end
  end

  class VersionChange
    Removed = Struct.new(:type, :name, :options) do
      def transformations = [['removed', type, name, options]]
    end

    class DefaultSort
      def initialize(type, from) = @values = [type, from]
      attr_reader :values
    end

    class RemovedFilter
      attr_reader :type, :name

      def initialize(type, name, &condition)
        @type = type
        @name = name
        @condition = condition
      end

      def transformations = [['filter', type, name, @condition ? @condition.call(2) : nil]]
    end

    class RemovedSort
      def initialize(type, name, **options) = @values = [type, name, options.to_a]
      def transformations = [['sort', *@values]]
    end
  end

  module Adapting; end
  module Naming; end
  module Sorting; end
  module Filtering; end
  module Paging; end
  module Anchoring; end
  module Fields; end
  module Including; end
  module QueryInterface; end

  class Edition
    def self.current = 'edition-1'
  end
end
