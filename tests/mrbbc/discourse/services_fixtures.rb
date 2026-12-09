# frozen_string_literal: true

# The Discourse and Rails services the pinned lib/top_menu.rb, onebox/domain_checker.rb, markdown_endpoint/emoji_converter.rb
# and truncate_logs_formatter.rb read, as explicit fixtures loaded by both the CRuby reference and the native build of
# tests/bc2cpp/mrbbc_discourse_services.rb. The entry sets them from its arguments.

module SiteSetting
  @values = {}

  def self.set(name, value)
    @values[name] = value
  end

  def self.blocked_onebox_domains = @values.fetch(:blocked_onebox_domains)
end

# UpcomingChanges.enabled?: the state the entry sets; :unknown raises the ArgumentError the pinned lib/upcoming_changes.rb
# raises for a change that is not registered yet.
module UpcomingChanges
  @state = false

  def self.set(state)
    @state = state
  end

  def self.enabled?(name)
    raise ArgumentError, "Unknown upcoming change: #{name}" if @state == :unknown

    @state
  end
end

# Discourse.filters and anonymous_filters, as the pinned lib/discourse.rb defines them.
module Discourse
  def self.filters = %i[latest unread new unseen top read posted bookmarks hot]
  def self.anonymous_filters = %i[latest top categories hot]
end

# Emoji: the code regexp as the pinned app/models/emoji.rb defines it, and a small table for the lookups.
class Emoji
  EMOJI_CODE_REGEXP = /:([\w\-+]+(?::t\d)?):/
  CUSTOM = %w[parrot discourse].freeze
  ALIASES = { "thumbsup" => "+1", "happy" => "smile" }.freeze
  UNICODE = { "smile" => "\u{1F604}", "+1" => "\u{1F44D}", "+1:t2" => "\u{1F44D}\u{1F3FB}", "heart" => "❤️",
              "denied" => "" }.freeze

  def self.custom?(name) = CUSTOM.include?(name)
  def self.resolve_alias(name) = ALIASES[name] || name
  def self.lookup_unicode(name) = UNICODE[name]
end

# ActiveSupport::Logger::SimpleFormatter and ActiveSupport::TaggedLogging::Formatter: TruncateLogsFormatter defines its own
# call, so only the names are needed.
module ActiveSupport
  class Logger
    class SimpleFormatter
      def call(severity, timestamp, progname, msg) = "#{msg}\n"
    end
  end

  module TaggedLogging
    module Formatter
      def tags_text = ""
    end
  end
end
