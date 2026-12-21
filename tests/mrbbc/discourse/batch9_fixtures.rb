# Fixtures for tests/bc2cpp/mrbbc_discourse_batch9.rb: what the pinned Onebox::Normalizer, HighlightJs and
# Faker::Discourse call outside themselves: HTMLEntities,
# Sanitize, Onebox::Helpers, VendoredAssets (a scratch directory the driver prepares), the multisite and global-setting lookups,
# SiteSetting, Discourse.current_hostname and Faker::Base.
class HTMLEntities
  def decode(text) = text.gsub('&amp;', '&').gsub('&lt;', '<').gsub('&gt;', '>')
end

module Sanitize
  def self.fragment(text) = text.gsub(/<[^>]*>/, '')
end

module Onebox
  module Helpers
    def self.truncate(text, length) = text.size > length ? "#{text[0, length]}..." : text
    def self.normalize_url_for_output(url) = url.start_with?('//') ? "https:#{url}" : url
  end
end

module VendoredAssets
  def self.path(name) = "#{$root}/assets/#{name}"
end

module RailsMultisite
  module ConnectionManagement
    def self.current_db = 'default'
  end
end

module GlobalSetting
  def self.asset_url_salt = 'salt'
end

module SiteSetting
  def self.highlighted_languages = 'ruby|go|missing'
end

module Discourse
  def self.current_hostname = 'forum.example'
end

module Digest
  # a deterministic stand-in with the same shape as a SHA-1 hex digest (40 lowercase hex digits), the same on both sides
  class SHA1
    def self.hexdigest(text)
      h = 5381
      text.each_byte { |b| h = (h * 33 + b) % 4_294_967_296 }
      format = h.to_s(16).rjust(8, '0')
      format * 5
    end
  end
end

module Faker
  class Base
    def self.fetch(key) = "fetched:#{key}"
  end
end
