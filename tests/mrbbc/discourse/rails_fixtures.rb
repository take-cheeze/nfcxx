# frozen_string_literal: true

# The Discourse and Rails services the pinned lib/slug.rb and lib/image_sizer.rb read (CGI.escape is in cgi_fixture.rb), as explicit fixtures loaded by both
# the CRuby reference and the native build of tests/bc2cpp/mrbbc_discourse_rails.rb. Each entry sets them from its arguments.

# SiteSetting: the settings these files read, assigned by the entry (defaults from the pinned config/site_settings.yml).
module SiteSetting
  @values = { slug_generation_method: "ascii", default_locale: "en", max_image_width: 690, max_image_height: 500 }

  def self.set(name, value)
    @values[name] = value
  end

  def self.slug_generation_method = @values[:slug_generation_method]
  def self.default_locale = @values[:default_locale]
  def self.max_image_width = @values[:max_image_width]
  def self.max_image_height = @values[:max_image_height]
end

# I18n.with_locale: records the locale and yields (the fixture's transliteration has no locale rules).
module I18n
  @locales = []

  def self.locales_used = @locales

  def self.with_locale(locale)
    @locales << locale
    yield
  end
end

# Emoji::EMOJI_CODE_REGEXP, as the pinned app/models/emoji.rb defines it.
class Emoji
  EMOJI_CODE_REGEXP = /:([\w\-+]+(?::t\d)?):/
end
