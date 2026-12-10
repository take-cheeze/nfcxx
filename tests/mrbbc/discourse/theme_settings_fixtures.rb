# Fixtures for tests/bc2cpp/mrbbc_discourse_theme_settings.rb: what the pinned lib/theme_settings_manager.rb and its type
# subclasses call outside themselves. ThemeSetting.types is Discourse's own Enum (lib/enum.rb, loaded before this file);
# ThemeSetting rows and Theme keep their settings in an array instead of the database (and Upload and ThemeField rows
# likewise, with Discourse.store's CDN URLs), ThemeSettingsValidator checks
# integers, floats, bools, enums and min/max the way app/services/theme_settings_validator.rb words its errors, and
# JSON.parse reads only flat objects of strings.
class String
  def constantize = split('::').inject(Object) { |scope, name| scope.const_get(name) }

  def demodulize
    i = rindex('::')
    i ? self[(i + 2)..] : self
  end
end

module Discourse
  class InvalidParameters < StandardError; end

  class Store
    def cdn_url(url) = "https://cdn.example.com#{url}"
  end

  def self.store = @store ||= Store.new
end

class Upload
  attr_reader :id, :url

  def initialize(id, url)
    @id = id
    @url = url
  end

  def present? = true
  def blank? = false

  def self.rows = @rows ||= [new(1, '/uploads/logo.png'), new(2, '/uploads/banner.png')]
  def self.find_by(url:) = rows.find { |upload| upload.url == url }
  def self.find_by_id(id) = rows.find { |upload| upload.id == id }
end

class ThemeField
  attr_reader :name, :type_id, :upload_id

  def self.types
    @types ||= Enum.new(html: 0, scss: 1, theme_upload_var: 2, theme_color_var: 3, theme_var: 4, yaml: 5, js: 6)
  end

  def initialize(name, type_id, upload_id)
    @name = name
    @type_id = type_id
    @upload_id = upload_id
  end

  def present? = true
  def blank? = false
end

class FieldList
  def initialize
    @fields = []
  end

  def <<(field)
    @fields << field
    self
  end

  def find_by(name:, type_id:) = @fields.find { |field| field.name == name && field.type_id == type_id }
end

class Group
  AUTO_GROUPS = { everyone: 0, admins: 1, moderators: 2, staff: 3, trust_level_0: 10, logged_in_users: 9 }.freeze
end

module SiteSetting
  @granular = false

  def self.granular_anonymous_and_logged_in_groups_permissions = @granular

  def self.granular_anonymous_and_logged_in_groups_permissions=(value)
    @granular = value
  end
end

module JSON
  class ParserError < StandardError; end

  def self.parse(text)
    raise TypeError, 'no implicit conversion of nil into String' unless text.is_a?(::String)
    raise ParserError, "unexpected token at '#{text}'" unless text.start_with?('{') && text.end_with?('}')

    text[1..-2].scan(/"([^"]*)"\s*:\s*"([^"]*)"/).to_h
  end
end

class ThemeSetting
  def self.types
    @types ||= Enum.new(integer: 0, float: 1, string: 2, bool: 3, list: 4, enum: 5, upload: 6, objects: 7)
  end

  attr_reader :name, :data_type, :theme, :value

  def present? = true

  def initialize(name:, data_type:, theme:, value: nil)
    @name = name
    @data_type = data_type
    @theme = theme
    @value = value
  end

  def save!
    theme.theme_settings << self
    theme.log << "create #{name}=#{value.inspect}"
    true
  end

  def update!(args)
    @value = args.fetch(:value)
    theme.log << "update #{name}=#{@value.inspect}"
    true
  end
end

class Theme
  attr_reader :theme_settings, :theme_fields, :log

  def initialize
    @theme_settings = []
    @theme_fields = FieldList.new
    @log = []
  end
end

module ThemeSettingsValidator
  def self.validate_value(value, type, opts)
    types = ThemeSetting.types
    errors = []
    case type
    when types[:integer]
      return ['Value must be an integer.'] unless value.to_s.match?(/\A-?\d+\z/)
    when types[:float]
      return ['Value must be a number.'] unless value.to_s.match?(/\A-?\d+(\.\d+)?\z/)
    when types[:bool]
      return ['Value must be true or false.'] unless ['true', 'false', true, false].include?(value)
    when types[:enum]
      return ["Value must be one of #{opts[:choices].join(', ')}."] unless
        opts[:choices].include?(value) || opts[:choices].map(&:to_s).include?(value.to_s)
    end
    if types[:integer] == type || types[:float] == type
      errors << "Value must be at least #{opts[:min]}." if opts[:min] && value.to_f < opts[:min]
      errors << "Value must be at most #{opts[:max]}." if opts[:max] && value.to_f > opts[:max]
    end
    errors
  end
end
