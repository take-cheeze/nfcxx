# Entry point for tests/bc2cpp/mrbbc_discourse_validators.rb: the pinned lib/validators/*.rb site-setting validators, with
# the ActiveSupport stand-in (active_support_prelude.rb) and the SiteSetting/I18n/CategoriesController fixtures
# (validators_fixtures.rb).
#
#   GROUP   one of lists, numbers, logins, email, locale, misc, regex, more
#
# Each line is one validator under one set of settings: for every value, valid_value? and then error_message.
def show(v)
  case v
  when nil then 'nil'
  when true, false then v.to_s
  when Integer then "i#{v}"
  when Float then "f#{v}"
  when String then "s#{v.bytesize}:#{v}"
  when Array then "[#{v.map { |x| show(x) }.join(',')}]"
  else "?#{v.class}"
  end
end

def check(validator, values, settings = {})
  settings.each { |k, v| SiteSetting.set(k, v) }
  results = values.map { |v| "#{show(v)}=>#{show(validator.valid_value?(v))}/#{show(validator.error_message)}" }
  puts "#{validator.class} #{results.join(' ')}"
end

# a setting validator built on the RegexSettingValidation mixin, as lib/site_settings/validations.rb's validators are
class RegexHost
  include RegexSettingValidation

  def initialize(opts = {})
    initialize_regex_opts(opts)
  end

  def check(val) = [regex_match?(val), @regex_fail, @regex_error]
end

case ARGV[0]
when 'lists'
  check(ColorListValidator.new, ['ffffff|000000', 'FFF', 'abcdeg', '', '123456|', '|123456', 'a1B2c3|zzzzzz', "ffffff\n"])
  check(MarkdownLinkifyTldsValidator.new, ['com|net', '*', 'co*', ''])
when 'regex'
  check(RegexpListValidator.new, ['a|b', '[a-z]+', '\\d{2,}|^x$', ''])
  # a pattern that does not compile: the rescue keeps it and the message, which is Onigmo's in CRuby and mruby-onig's
  # natively, so the message is left out of the comparison
  v = RegexpListValidator.new
  ['(unclosed', 'ok|*bad|(also', '[z-a]|x', 'fine|a)'].each do |list|
    puts "#{show(list)}=>#{show(v.valid_value?(list))}/#{v.error_message.sub(/ message=.*\)\z/, ' message=...)')}"
  end
  [['^\\d+$', nil, %w[123 abc 12a]], ['dog', 'custom.key', %w[hotdog cat]], [nil, nil, ['anything']]].each do |regex, error, values|
    opts = {}
    opts[:regex] = regex if regex
    opts[:regex_error] = error if error
    host = RegexHost.new(opts)
    puts values.map { |v| "#{show(v)}=>#{show(host.check(v))}" }.join(' ')
  end
when 'numbers'
  check(CategorySearchPriorityWeightsValidator.new(name: 'category_search_priority_low_weight'), ['0.5', '1', '2', 'abc', '0'])
  check(CategorySearchPriorityWeightsValidator.new(name: 'category_search_priority_high_weight'), ['1.5', '1', '0', '10'])
  check(CategorySearchPriorityWeightsValidator.new(name: :other_setting), ['0.5', '2'])
  check(CategoriesTopicsValidator.new, ['0', '5', '4', '10', 'abc', '05', '-1', ' 5', ''])
  check(DeleteRejectedEmailAfterDaysValidator.new, ['90', '89', '36500', '36501', 'abc', '120'], delete_email_logs_after_days: 90)
  check(DeleteRejectedEmailAfterDaysValidator.new, ['0', '1'], delete_email_logs_after_days: 0)
  check(ContentLocalizationLocalesValidator.new, ['', 'en', 'en|fr|de', 'en|fr|de|ja'], content_localization_max_locales: 3)
  check(ContentLocalizationLocalesValidator.new, ['', 'en'], content_localization_max_locales: 0)
  check(DefaultComposerCategoryValidator.new, ['1', '2', 'abc'], allow_uncategorized_topics: false, uncategorized_category_id: 1)
  check(DefaultComposerCategoryValidator.new, ['1', '2'], allow_uncategorized_topics: true, uncategorized_category_id: 1)
  check(DefaultComposerCategoryValidator.new, ['abc', '0'], allow_uncategorized_topics: false, uncategorized_category_id: 0)
when 'logins'
  [[false, false, false], [true, false, false], [true, true, true], [true, true, false]].each do |local, via_email, connect|
    check(EnableLocalLoginsViaCodeValidator.new, %w[f t],
          enable_local_logins: local, enable_local_logins_via_email: via_email, enable_discourse_connect: connect)
    check(EnableLocalLoginsViaEmailValidator.new, %w[f t], enable_local_logins: local)
  end
  [['', 'longenoughsecret', 'no'], ['https://sso', 'short', 'no'], ['https://sso', 'longenoughsecret', 'staff'],
   ['https://sso', 'longenoughsecret', 'no'], ['  ', 'x' * 10, 'all'], ['https://sso', 'x' * 9, 'no']].each do |url, secret, enforce|
    v = EnableSsoValidator.new
    check(v, %w[f t], discourse_connect_url: url, discourse_connect_secret: secret, enforce_second_factor: enforce)
    puts "2fa=#{v.is_2fa_enforced?} min=#{EnableSsoValidator::MIN_SECRET_LENGTH}"
  end
  [true, false].each { |editable| check(SsoOverridesEmailValidator.new, %w[f t], email_editable: editable) }
when 'email'
  [[false, false], [true, false], [false, true], [true, true]].each do |staged, reply|
    check(EnablePrivateEmailMessagesValidator.new, %w[f t], enable_staged_users: staged, reply_by_email_enabled: reply)
  end
  [['', false], ['', true], ['reply+%{reply_key}@example.com', false], ['reply+%{reply_key}@example.com', true], [' ', true]]
    .each do |address, polling|
    check(ReplyByEmailEnabledValidator.new, %w[f t], reply_by_email_address: address, email_polling_enabled: polling)
  end
  [['', '', ''], ['example.com', '', ''], ['example.com', 'admin@example.com', '{}'], ['example.com', 'admin@example.com', ' '],
   [nil, 'a', 'b']].each do |hd, admin, json|
    check(GoogleOauth2HdGroupsValidator.new, %w[f t], google_oauth2_hd: hd,
                                                      google_oauth2_hd_groups_service_account_admin_email: admin,
                                                      google_oauth2_hd_groups_service_account_json: json)
  end
when 'locale'
  [true, false].each do |on|
    check(AllowUserLocaleEnabledValidator.new, %w[f t], allow_user_locale: on)
    check(ContentLocalizationCrawlerParamValidator.new, %w[f t], set_locale_from_param: on)
  end
  [[true, 'en|fr'], [true, ''], [false, 'en|fr'], [true, nil]].each do |allow, locales|
    check(LanguageSwitcherSettingValidator.new, %w[none header],
          allow_user_locale: allow, content_localization_supported_locales: locales)
  end
when 'misc'
  [true, false].each do |on|
    check(SearchTokenizeChineseValidator.new, %w[t f], search_tokenize_japanese: on)
    check(SearchTokenizeJapaneseValidator.new, %w[t f], search_tokenize_chinese: on)
    check(ExternalSystemAvatarsValidator.new, %w[t f], unicode_usernames: on)
  end
  [[], [1], [1, 2]].each { |list| check(SelectableAvatarsModeValidator.new, %w[disabled everyone], selectable_avatars: list) }
  ['', 'https://avatars.example.com/{username}', ' '].each do |url|
    check(UnicodeUsernameValidator.new, %w[t f], external_system_avatars_url: url)
  end
when 'more'
  check(AllowedIframesValidator.new, ['https://example.com/embed/', 'https://a.example/x|http://b.example/y/z', 'https://example.com',
                                      'ftp://example.com/x', 'https://a/|bad', ''])
  check(CspScriptSrcValidator.new, ["'unsafe-eval'", "'wasm-unsafe-eval'|'sha256-abc+/='", "'sha512-x_y-z=='",
                                    "'sha1-abc'", "unsafe-eval", "'unsafe-eval'|'unsafe-inline'", ''])
  check(CssColorValidator.new, ['#fff', '#FFFFFF', '#ffff', 'red', 'RebeccaPurple', 'AliceBlue', 'notacolor', '', nil])
  [['aws_mediaconvert', '', false, 'k', 's'], ['aws_mediaconvert', 'arn', false, '', 's'], ['aws_mediaconvert', 'arn', true, '', ''],
   ['aws_mediaconvert', 'arn', false, 'k', 's'], ['other', '', false, '', '']].each do |service, arn, iam, key, secret|
    check(VideoConversionEnabledValidator.new, %w[f t], video_conversion_service: service, mediaconvert_role_arn: arn,
                                                        s3_use_iam_profile: iam, s3_access_key_id: key, s3_secret_access_key: secret)
  end
  check(RandomUsernameWordListValidator.new, ['alpha|beta', 'Alpha|beta', 'ok|no way', '', '|', 'a.b|c-d', 'x_|y', nil])
  [1, 3].each do |id|
    check(AllowUncategorizedTopicsValidator.new, %w[f t], uncategorized_category_id: id)
  end
end
