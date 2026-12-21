# Entry point for tests/bc2cpp/mrbbc_discourse_batch8.rb: the pinned migration/base_dropper.rb, column_dropper.rb, table_dropper.rb,
# badge_posts_view_manager.rb, admin_dashboard/reports/layout_updater.rb, stylesheet/manager/scss_checker.rb and
# validators/pop3_polling_enabled_setting_validator.rb, with batch8_fixtures.rb.
#
#   GROUP  one of names, droppers, view, layout, scss, pop3
def attempt
  yield
rescue StandardError => e
  "#{e.class}: #{e.message}"
end

def log = DB.log.map { |sql| sql }.tap { DB.log.clear }

case ARGV[0]
when 'names'
  b = Migration::BaseDropper
  puts b.readonly_function_name('posts'), b.readonly_function_name('posts', 'raw'), b.readonly_trigger_name('posts'),
       b.readonly_trigger_name('posts', 'raw'), b.old_readonly_function_name('posts', 'raw')
  puts b.function_schema_exists?
  puts b.readonly_function_name('posts', with_schema: false)
  DB.exec('CREATE SCHEMA x')
  puts b.function_schema_exists?, b.readonly_function_name('posts'), b.old_readonly_function_name('posts')
  puts b.readonly_function_name('t', 'c', with_schema: false)
  puts b.existing_discourse_function_names.inspect
  puts log
when 'droppers'
  Migration::TableDropper.read_only_table('widgets')
  puts log
  Migration::TableDropper.execute_drop('widgets')
  puts log
  Migration::ColumnDropper.mark_readonly('widgets', 'color')
  puts log
  DB.has_default = true
  puts attempt { Migration::ColumnDropper.mark_readonly('widgets', 'color') }
  puts log.size
  Migration::ColumnDropper.execute_drop(:widgets, [:color, 'size'])
  puts log
when 'view'
  puts BadgePostsViewManager.badge_posts_view_exists?
  BadgePostsViewManager.create!
  puts BadgePostsViewManager.badge_posts_view_exists?, DB.log.first
  BadgePostsViewManager.drop!
  puts BadgePostsViewManager.badge_posts_view_exists?, DB.log.last
  puts attempt { BadgePostsViewManager.drop! }
when 'layout'
  updater = AdminDashboard::Reports::LayoutUpdater
  items = [{ source: 'core', identifier: 'users', rows: 2 }, { source: 'core', identifier: 'topics', cols: 3 }]
  updater.call(items: items, guardian: :admin)
  puts AdminDashboardReport.calls.inspect
  AdminDashboardReport.calls.clear
  updater.call(items: [], guardian: :admin)
  puts AdminDashboardReport.calls.inspect
  AdminDashboardReport.calls.clear
  puts attempt { updater.call(items: [{ source: 'plugin', identifier: 'x' }], guardian: :admin) }
  puts attempt { updater.call(items: [{ source: 'core', identifier: 'secret' }], guardian: :admin) }
  puts attempt { updater.call(items: items, guardian: :nobody) }
  puts AdminDashboardReport.calls.inspect
when 'scss'
  checker = Stylesheet::Manager::ScssChecker.new('desktop_theme', [1, 3])
  puts checker.has_scss(1), checker.has_scss(3), checker.has_scss(2)
  puts Theme.last_query.calls.inspect
  puts Stylesheet::Manager::ScssChecker.new(:embedded_theme, [1]).has_scss(1)
  puts Theme.last_query.calls.inspect
  puts Stylesheet::Manager::ScssChecker.new(:common_theme, [1]).has_scss(1), Theme.last_query.calls.inspect
  puts Stylesheet::Manager::ScssChecker.new(:mobile, [1]).has_scss(9), Theme.last_query.calls.inspect
when 'pop3'
  validator = POP3PollingEnabledSettingValidator.new
  puts validator.valid_value?('f')
  puts validator.valid_value?('t'), EmailSettingsValidator.attempts
  puts validator.valid_value?('t'), EmailSettingsValidator.attempts, validator.error_message.inspect
  EmailSettingsValidator.outcome = :argument
  failing = POP3PollingEnabledSettingValidator.new
  puts failing.valid_value?('t'), failing.error_message
  puts failing.valid_value?('t'), EmailSettingsValidator.attempts
  EmailSettingsValidator.outcome = :io
  puts POP3PollingEnabledSettingValidator.new.valid_value?('t')
  EmailSettingsValidator.outcome = :other
  puts attempt { POP3PollingEnabledSettingValidator.new.valid_value?('t') }
  EmailSettingsValidator.outcome = nil
  SiteSetting.set(:host, '')
  empty = POP3PollingEnabledSettingValidator.new
  puts empty.valid_value?('t'), empty.error_message
  SiteSetting.set(:host, 'h')
  SiteSetting.set(:username, nil)
  puts POP3PollingEnabledSettingValidator.new.error_message
  SiteSetting.set(:username, 'u')
  SiteSetting.set(:password, ' ')
  puts POP3PollingEnabledSettingValidator.new.error_message
end
