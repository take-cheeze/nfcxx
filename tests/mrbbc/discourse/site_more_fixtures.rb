# Fixtures for tests/bc2cpp/mrbbc_discourse_site_more.rb: what the pinned JsonApiKit request contracts, inputs and
# families, Declarations::Relationship::ToOne, DefaultSorts, DiscourseId, DiscourseLograge, TagLocalizationCreator,
# VendoredAssets, FlagQuery, SmtpProviderOverrides, Dsa::AppealInstructions, MarkdownEndpoint::VaryMiddleware,
# Sidekiq::SuppressUserEmailErrors, GCStatInstrumenter and RequestTracker::RateLimiters call outside themselves. Each
# stand-in keeps what it is given, so the entry can print it.
module JsonApiKit
  class Request
    attr_reader :params

    def initialize(params) = @params = params

    class Contract
      module Fields
        def fields? = true
      end

      module Including
        def including? = true
      end

      module Sorting
        def sorting? = true
      end

      module Filtering
        def filtering? = true
      end

      module Paging
        def paging? = true
      end

      class Errors
        def initialize = @list = []
        def to_a = @list
        def add(attribute, kind, **options) = @list << [attribute, kind, options[:message]]
        def of_kind?(attribute, kind) = @list.any? { |a, k,| a == attribute && k == kind }
      end

      def errors = @errors ||= Errors.new
      def check(path) = check_filter_name(path)

      private

      def check_filter_name(path) = errors.add(:filter, :base, message: "base #{path.name}")
    end

    class Input
      def self.with_defaults(parameters, resource:, default_sorts:)
        return parameters if parameters.key?('sort')

        parameters.merge('sort' => default_sorts.for(resource))
      end

      def initialize(parameters, resource:, default_sorts:)
        @parameters = parameters
        @resource = resource
        @default_sorts = default_sorts
      end

      def describe = [contract_class.to_s, contract_parameters]

      private

      attr_reader :resource, :default_sorts

      def contract_parameters = @parameters
    end

    class Family
      def initialize(glossary:, resource:)
        @glossary = glossary
        @resource = resource
      end
    end
  end

  module Linkage
    class ToOne
      attr_reader :records, :filtering

      def initialize(records, filtering:)
        @records = records
        @filtering = filtering
      end
    end
  end

  module Document
    class RelatedResource; end

    module Relationship
      class ToOne; end
    end
  end

  module Declarations
    class Relationship
      attr_reader :name

      def initialize(name) = @name = name
    end
  end

  class DefaultSorts
    class History
      def self.built = @built ||= []

      def initialize(resource:, changes:)
        @resource = resource
        @changes = changes
      end

      def ordering
        History.built << @resource.class.to_s
        "#{@changes.join('+')}:#{@resource.class.to_s.downcase}"
      end
    end
  end
end

module SiteSetting
  class << self
    attr_accessor :discourse_id_provider_url, :dsa_reporting_enabled, :dsa_moderation_appeal_email
  end
end

module GlobalSetting
  def self.smtp_authentication = 'plain'
  def self.skip_per_ip_rate_limit_trust_level = 2
end

module Rails
  class Root
    def join(*parts) = "/var/www/discourse/#{parts.join('/')}"
  end

  def self.root = Root.new
end

module Discourse
  class NotFound < StandardError; end
end

class Guardian
  def self.checked = @checked ||= []

  def initialize(user) = @user = user

  def ensure_can_localize_tag!(tag)
    Guardian.checked << [@user, tag]
    raise Discourse::NotFound, 'not allowed' if @user == :anon
  end
end

class TagLocalization
  def self.create!(**attrs) = attrs.to_a.map { |k, v| "#{k}=#{v.inspect}" }.join(' ')
end

module RequestConstraint
  VARY_ACCEPT_ENV_KEY = 'discourse.markdown.vary_accept'
end

module Jobs
  class UserEmail; end
  class Other; end

  class HandledExceptionWrapper < StandardError
    attr_reader :wrapped

    def initialize(wrapped)
      @wrapped = wrapped
      super("wrapped #{wrapped.message}")
    end
  end
end

module Sidekiq; end

module GCStat
  STATS = [{ time: 10, major_gc_count: 1, minor_gc_count: 5 }, { time: 1510, major_gc_count: 3, minor_gc_count: 12 }].freeze

  def self.next_stat
    @n = (@n || -1) + 1
    STATS[@n % 2]
  end
end

module GC
  def self.stat = GCStat.next_stat
end

module RequestTracker
  module RateLimiters
    class Base
      def initialize(request, cookie)
        @request = request
        @cookie = cookie
      end
    end
  end
end
