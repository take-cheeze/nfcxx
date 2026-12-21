# Fixtures for tests/bc2cpp/mrbbc_discourse_batch6.rb: what the pinned SeedData::AdminDashboardReports,
# AdminDashboard::Reports::Mounter, EmailTemplatesFinder, Reviewable::EditableFields and SidekiqLogsterReporter call outside
# themselves: an in-memory AdminDashboardReport table, SiteSetting, the report Registry and a provider, Discourse's errors,
# Reviewable's Collection and Item (with an Enumerable stand-in), and Logster with a recording logger.
# The runtime does not supply Enumerable to a program's classes (a world compiles mruby's mrblib/enum.rb); this is a stand-in with the
# three methods the test calls, in Ruby, so the CRuby reference runs the same code.
module Enumerable
  def map
    result = []
    each { |item| result << yield(item) }
    result
  end

  def count
    total = 0
    each { |_item| total += 1 }
    total
  end

  def first
    each { |item| return item }
    nil
  end
end

module ActiveRecord
  class Base; end
end

module SiteSetting
  @values = { admin_dashboard_reports_seeded: false }

  def self.admin_dashboard_reports_seeded = @values[:admin_dashboard_reports_seeded]
  def self.set(name, value) = @values[name] = value
end

class AdminDashboardReport
  VISIBLE_CAP = 3
  ROWS = []
  Row = Struct.new(:source, :identifier)

  def self.find_by(source:, identifier:) = ROWS.find { |row| row.source == source && row.identifier == identifier }
  def self.count = ROWS.size
  def self.create!(source:, identifier:) = Row.new(source, identifier).tap { |row| ROWS << row }
  def self.find_or_create_by!(source:, identifier:) = find_by(source: source, identifier: identifier) || create!(source: source, identifier: identifier)

  def self.where(source:, identifier:)
    Relation.new(ROWS.select { |row| row.source == source && row.identifier == identifier })
  end

  class Relation
    def initialize(rows) = @rows = rows
    def delete_all = @rows.each { |row| ROWS.delete(row) }.size
  end
end

module AdminDashboard
  module Reports
    module CoreReportProvider
      SOURCE_NAME = 'core'
    end

    class Provider
      def initialize(ids) = @ids = ids
      def accessible_ids(wanted, guardian:) = wanted.select { |id| @ids.include?(id) && guardian != :nobody }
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

  def self.reset_active_record_cache_if_needed(_ex) = nil
  def self.current_hostname = 'forum.example'
end

class Reviewable < ActiveRecord::Base
  class Item
    attr_reader :id
    def initialize(id) = @id = id
  end

  class Collection
    include Enumerable

    def initialize = @content = []
    def each(&block) = @content.each(&block)
  end
end

module Jobs
  class HandledExceptionWrapper < StandardError; end
end

unless defined?(Logger)
  class Logger
    module Severity
      DEBUG = 0
      INFO = 1
      WARN = 2
      ERROR = 3
      FATAL = 4
    end
  end
end

module Logster
  def self.add_to_env(env, key, value) = env[key] = value

  class Recorder
    attr_reader :lines

    def initialize = @lines = []

    def add_with_opts(severity, text, program, opts)
      @lines << [severity, text, program, opts[:exception_class], opts[:exception_message], opts[:context].to_a, opts[:backtrace]&.size]
    end

    def fatal(text) = @lines << [:fatal, text.lines.first.chomp]
  end

  def self.logger = @logger ||= Recorder.new

  class Logger
    LOGSTER_ENV = 'logster_env'
  end
end
