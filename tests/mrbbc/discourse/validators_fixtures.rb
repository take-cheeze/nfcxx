# frozen_string_literal: true

# The Discourse services the pinned lib/validators/*.rb read, as explicit fixtures loaded by both the CRuby reference and
# the native build of tests/bc2cpp/mrbbc_discourse_validators.rb. ActiveSupport's blank?/present? come from
# active_support_prelude.rb.

# SiteSetting: the settings the validators read. The entry assigns each one before a validator reads it; reading one it
# did not assign raises KeyError.
module SiteSetting
  @values = {}

  def self.set(name, value)
    @values[name] = value
  end

  def self.allow_uncategorized_topics = @values.fetch(:allow_uncategorized_topics)
  def self.allow_user_locale = @values.fetch(:allow_user_locale)
  def self.content_localization_max_locales = @values.fetch(:content_localization_max_locales)
  def self.content_localization_supported_locales = @values.fetch(:content_localization_supported_locales)
  def self.delete_email_logs_after_days = @values.fetch(:delete_email_logs_after_days)
  def self.discourse_connect_secret = @values.fetch(:discourse_connect_secret)
  def self.discourse_connect_url = @values.fetch(:discourse_connect_url)
  def self.email_editable? = @values.fetch(:email_editable)
  # Discourse's own method (pop3 polling or a plugin's poller), here a setting
  def self.email_polling_enabled? = @values.fetch(:email_polling_enabled)
  def self.enable_discourse_connect = @values.fetch(:enable_discourse_connect)
  def self.enable_local_logins = @values.fetch(:enable_local_logins)
  def self.enable_local_logins_via_email = @values.fetch(:enable_local_logins_via_email)
  def self.enable_staged_users = @values.fetch(:enable_staged_users)
  # an enum setting: the ? form answers its value ("no", "staff" or "all")
  def self.enforce_second_factor? = @values.fetch(:enforce_second_factor)
  def self.external_system_avatars_url = @values.fetch(:external_system_avatars_url)
  def self.google_oauth2_hd = @values.fetch(:google_oauth2_hd)
  def self.google_oauth2_hd_groups_service_account_admin_email = @values.fetch(:google_oauth2_hd_groups_service_account_admin_email)
  def self.google_oauth2_hd_groups_service_account_json = @values.fetch(:google_oauth2_hd_groups_service_account_json)
  def self.mediaconvert_role_arn = @values.fetch(:mediaconvert_role_arn)
  def self.reply_by_email_address = @values.fetch(:reply_by_email_address)
  def self.reply_by_email_enabled = @values.fetch(:reply_by_email_enabled)
  def self.s3_access_key_id = @values.fetch(:s3_access_key_id)
  def self.s3_secret_access_key = @values.fetch(:s3_secret_access_key)
  def self.s3_use_iam_profile = @values.fetch(:s3_use_iam_profile)
  def self.search_tokenize_chinese = @values.fetch(:search_tokenize_chinese)
  def self.search_tokenize_japanese = @values.fetch(:search_tokenize_japanese)
  def self.selectable_avatars = @values.fetch(:selectable_avatars)
  def self.set_locale_from_param = @values.fetch(:set_locale_from_param)
  def self.uncategorized_category_id = @values.fetch(:uncategorized_category_id)
  def self.unicode_usernames = @values.fetch(:unicode_usernames)
  def self.video_conversion_service = @values.fetch(:video_conversion_service)
end

# I18n.t: the key and its interpolation options, marked (the fixture has no translations).
module I18n
  def self.t(key, **options)
    return "t(#{key})" if options.empty?

    "t(#{key} #{options.map { |k, v| "#{k}=#{v}" }.join(' ')})"
  end
end

# Category.exists?(id): whether a category of the id exists; the fixture's categories are 1 and 2.
class Category
  IDS = [1, 2].freeze

  def self.exists?(id) = IDS.include?(id)
end

# UserNameSuggester.sanitize_username: a stand-in for the pinned lib/user_name_suggester.rb's (which reads SiteSetting and
# Unicode tables): the name with every character outside [a-z0-9_.-] removed after downcasing, and leading and trailing
# punctuation stripped.
module UserNameSuggester
  def self.sanitize_username(name)
    name.to_s.downcase.gsub(/[^a-z0-9_.\-]/, '').sub(/\A[_.\-]+/, '').sub(/[_.\-]+\z/, '')
  end
end

# CategoriesController::MIN_CATEGORIES_TOPICS, as the pinned app/controllers/categories_controller.rb defines it.
class CategoriesController
  MIN_CATEGORIES_TOPICS = 5
end
