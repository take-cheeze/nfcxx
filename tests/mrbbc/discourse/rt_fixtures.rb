# Fixtures for tests/bc2cpp/mrbbc_discourse_rt.rb: what the pinned RequestTracker::RateLimiters::Stack,
# PlaintextMentions, EmailAddressValidator, SiteSettings::DependencyGraph and JsonApiKit::ApiVersion call outside themselves. The CRuby reference
# loads the real tsort and date first; the native build gets the stand-ins below (a Tarjan TSort, a civil-date Date).
unless defined?(TSort)
  module TSort
    class Cyclic < StandardError; end

    def tsort
      result = []
      each_strongly_connected_component do |component|
        raise Cyclic, "topological sort failed: #{component.inspect}" if component.size > 1
        result << component.first
      end
      result
    end

    def strongly_connected_components
      result = []
      each_strongly_connected_component { |component| result << component }
      result
    end

    def each_strongly_connected_component
      index = {}
      low = {}
      stack = []
      on_stack = {}
      counter = [0]
      visit = nil
      visit = lambda do |node, emit|
        index[node] = low[node] = counter[0]
        counter[0] += 1
        stack.push(node)
        on_stack[node] = true
        tsort_each_child(node) do |child|
          if !index.key?(child)
            visit.call(child, emit)
            low[node] = low[child] if low[child] < low[node]
          elsif on_stack[child]
            low[node] = index[child] if index[child] < low[node]
          end
        end
        if low[node] == index[node]
          component = []
          loop do
            member = stack.pop
            on_stack[member] = false
            component.unshift(member)
            break if member == node
          end
          emit.call(component)
        end
      end
      emit = ->(component) { yield component }
      tsort_each_node { |node| visit.call(node, emit) unless index.key?(node) }
    end
  end
end

unless defined?(Date)
  class Date
    class Error < ArgumentError; end

    include Comparable
    attr_reader :year, :month, :day

    def self.civil(year, month, day) = new(year, month, day)

    def self.iso8601(text)
      year = text[0, 4].to_i
      month = text[5, 2].to_i
      day = text[8, 2].to_i
      leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0
      limit = [31, leap ? 29 : 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31][month - 1]
      raise Error, 'invalid date' if month < 1 || month > 12 || day < 1 || day > limit
      new(year, month, day)
    end

    def initialize(year, month, day)
      @year = year
      @month = month
      @day = day
    end

    def <=>(other) = [year, month, day] <=> [other.year, other.month, other.day]
    def hash = (year * 16 + month) * 32 + day
    def iso8601 = format('%04d-%02d-%02d', year, month, day)
  end
end

class Date
  TODAY = [2026, 12, 18].freeze

  def future? = (year <=> TODAY[0]).nonzero? ? year > TODAY[0] : (month <=> TODAY[1]).nonzero? ? month > TODAY[1] : day > TODAY[2]
end

module JsonApiKit
  class BadRequest < StandardError
    def status = 400
  end
end

module Mail
  class Field
    class ParseError < StandardError; end
    class IncompleteParseError < StandardError; end
  end

  class Address
    DECODED = { 'encoded@example.com' => 'encoded@example.com', 'broken@example.com' => nil }.freeze

    def initialize(email) = @email = email

    def decoded
      raise Field::ParseError, @email if @email.start_with?('raise')
      DECODED.fetch(@email, @email)
    end
  end
end

class User
  KNOWN = %w[alice bob_smith].freeze

  def self.normalize_username(name) = name.to_s.downcase

  def self.where(username_lower:, staged:)
    Relation.new(username_lower.select { |name| KNOWN.include?(name) })
  end

  class Relation
    def initialize(names) = @names = names
    def pluck(_column) = @names
  end
end

module SiteSetting
  class << self
    attr_accessor :enable_mentions, :unicode_usernames
  end
  self.enable_mentions = true
  self.unicode_usernames = false
end

module Discourse
  def self.base_path = '/forum'
end

module UrlHelper
  def self.encode_component(text) = text.gsub('_', '%5F')
end

module PrettyText
  module Helpers
    def self.format_username(text) = text.upcase
  end
end

module ERB
  module Util
    def self.html_escape(text)
      text.to_s.gsub('&', '&amp;').gsub('<', '&lt;').gsub('>', '&gt;').gsub('"', '&quot;').gsub("'", '&#39;')
    end
  end
end
