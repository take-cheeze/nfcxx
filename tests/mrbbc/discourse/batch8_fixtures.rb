# Fixtures for tests/bc2cpp/mrbbc_discourse_batch8.rb: what the pinned Migration::BaseDropper, ColumnDropper and TableDropper,
# BadgePostsViewManager, AdminDashboard::Reports::LayoutUpdater, Stylesheet::Manager::ScssChecker and
# POP3PollingEnabledSettingValidator call outside themselves: a DB that records the SQL it is given (and answers the existence
# queries from a few flags), the report table and registry, Theme's query chain, SiteSetting, I18n and the e-mail settings validator.
module DB
  @log = []
  @schema = false
  @view = false
  @has_default = false

  class << self
    attr_reader :log
    attr_writer :schema, :view, :has_default

    def exec(sql)
      @log << sql
      @schema = true if sql.include?('CREATE SCHEMA')
      if sql.start_with?('CREATE VIEW')
        @view = true
        return 1
      end
      if sql.start_with?('DROP VIEW')
        @view = false
        return 1
      end
      return(@schema ? 1 : 0) if sql.include?('information_schema.schemata')
      return(@view ? 1 : 0) if sql.include?('pg_catalog.pg_views')
      0
    end

    def query_single(sql, params = {})
      @log << "#{sql}|#{params.to_a.inspect}"
      return [@has_default] if sql.include?('column_default')
      %w[raise_a_readonly() raise_b_readonly()]
    end
  end
end

module AdminDashboard
  module Reports
    class Provider
      def initialize(ids) = @ids = ids
      def accessible_ids(wanted, guardian:) = wanted.select { |id| @ids.include?(id) && guardian != :nobody }.to_set
    end

    module Registry
      def self.provider_for(source) = source == 'core' ? Provider.new(%w[users topics]) : nil
    end
  end
end

module Discourse
  class InvalidParameters < StandardError
    def initialize(name) = super("invalid parameters: #{name}")
  end

  class InvalidAccess < StandardError; end
end

class AdminDashboardReport
  @calls = []

  class << self
    attr_reader :calls

    def transaction
      @calls << :begin
      yield
      @calls << :commit
    end

    def delete_all = @calls << :delete_all
    def insert_all(records) = @calls << records.map { |r| r.to_a }
  end
end

class Time
  def self.current = at(1_700_000_000)
end

module Stylesheet
  module Manager; end
end

class Theme
  def self.targets = { common: 0, mobile: 1, desktop: 2, embedded: 3 }

  class Query
    attr_reader :calls

    def initialize = @calls = []

    def where(*args)
      @calls << [:where, args.map { |a| plain(a) }]
      self
    end

    def plain(value)
      case value
      when Hash then value.to_a.map { |k, v| [k, plain(v)] }
      when Array then value.map { |v| plain(v) }
      else value
      end
    end

    def left_joins(name) = tap { @calls << [:left_joins, name] }
    def group(name) = tap { @calls << [:group, name] }
    def size = { 1 => 2, 3 => 1 }
  end

  def self.where(*args) = (@last = Query.new).where(*args)
  def self.last_query = @last
end

module SiteSetting
  @values = { host: 'pop.example', username: 'u', password: 'p', port: 995, ssl: true, verify: true }

  class << self
    def pop3_polling_host = @values[:host]
    def pop3_polling_username = @values[:username]
    def pop3_polling_password = @values[:password]
    def pop3_polling_port = @values[:port]
    def pop3_polling_ssl = @values[:ssl]
    def pop3_polling_openssl_verify = @values[:verify]
    def set(name, value) = @values[name] = value
  end
end

module I18n
  def self.t(key) = "t(#{key})"
end

module EmailSettingsExceptionHandler
  EXPECTED_EXCEPTIONS = [ArgumentError, IOError].freeze
end

module EmailSettingsValidator
  @attempts = 0

  class << self
    attr_accessor :outcome
    attr_reader :attempts

    def validate_pop3(**settings)
      @attempts += 1
      raise ArgumentError, 'bad credentials' if outcome == :argument
      raise IOError, 'closed' if outcome == :io
      raise 'unexpected' if outcome == :other
      settings.size
    end
  end
end
