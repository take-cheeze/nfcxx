# Entry point for tests/bc2cpp/mrbbc_discourse_theme_settings.rb: the pinned lib/theme_settings_manager.rb and its bool,
# enum, float, integer, string, icon, list and upload subclasses, with the fixtures of theme_settings_fixtures.rb.
#
#   GROUP   one of create, values, list, upload, checks
def attempt
  yield
rescue StandardError => e
  "#{e.class}: #{e.message}"
end

types = ThemeSetting.types
case ARGV[0]
when 'create'
  theme = Theme.new
  %i[integer float string bool list enum].each do |kind|
    setting = ThemeSettingsManager.create("#{kind}_setting", 1, types[kind], theme, description: "about #{kind}")
    puts [setting.class.name, setting.name.inspect, setting.type_name.inspect, setting.type, setting.description,
          setting.requests_refresh?.inspect, setting.disallowed_groups.inspect].join(' ')
  end
  icon = ThemeSettingsManager::Icon.new('logo_icon', 'star', theme)
  puts [icon.class.name, icon.type_name.inspect, icon.type.inspect, icon.value, icon.default_value, icon.opts.inspect].join(' ')
  puts attempt { ThemeSettingsManager.create('x', 1, 99, theme) }.split(':').first # no type of 99: nil.downcase
when 'values'
  theme = Theme.new
  count = ThemeSettingsManager.create('count', 3, types[:integer], theme, min: 1, max: 10)
  ratio = ThemeSettingsManager.create('ratio', '0.5', types[:float], theme)
  flag = ThemeSettingsManager.create('flag', 'true', types[:bool], theme, refresh: true)
  mode = ThemeSettingsManager.create('mode', 'dark', types[:enum], theme, choices: [1, 'dark', 'light'])
  title = ThemeSettingsManager.create('title', 'Hi', types[:string], theme, textarea: true)
  settings = [count, ratio, flag, mode, title]
  puts settings.map { |s| [s.value, s.default_value, s.value_for_editing, s.has_record?] }.inspect
  count.value = '7'
  ratio.value = 2
  flag.value = false
  mode.value = 1
  title.value = :sym
  puts settings.map(&:value).inspect, theme.theme_settings.map { |r| [r.name, r.data_type, r.value] }.inspect
  count.value = 8
  flag.value = 'true'
  mode.value = '1'
  puts settings.map(&:value).inspect, theme.theme_settings.size, theme.log
  puts [attempt { count.value = 'many' }, attempt { count.value = 0 }, attempt { count.value = 11 }].inspect
  puts [attempt { ratio.value = 'x' }, attempt { flag.value = 'yes' }, attempt { mode.value = 'blue' }].inspect
  puts attempt { count.value = nil }.inspect
  puts count.value.inspect, flag.requests_refresh?, title.textarea
  rows = theme.theme_settings
  puts rows.map { |r| ThemeSettingsManager.cast_row_value(r) }.inspect
when 'list'
  theme = Theme.new
  groups = ThemeSettingsManager.create('groups', '0|3', types[:list], theme, list_type: 'group',
                                                                           resolve_group_membership: true,
                                                                           disallowed_groups: '1|2')
  tags = ThemeSettingsManager.create('tags', 'a|0|b', types[:list], theme, list_type: 'tag')
  puts [groups.value, groups.default_value, groups.value_for_editing, groups.list_type].inspect
  puts [tags.value, tags.default_value, tags.value_for_editing, tags.resolve_group_membership?.inspect].inspect
  puts groups.resolve_group_membership?
  SiteSetting.granular_anonymous_and_logged_in_groups_permissions = true
  puts [groups.value, groups.default_value, groups.value_for_editing, tags.value].inspect
  groups.value = '0|1|2|9|3'
  tags.value = 'x|1|2'
  puts [groups.value, groups.value_for_editing, tags.value].inspect, theme.log
  SiteSetting.granular_anonymous_and_logged_in_groups_permissions = false
  puts groups.value
  open = ThemeSettingsManager.create('open', '', types[:list], theme, list_type: 'group')
  open.value = '1|2'
  puts open.value, open.disallowed_groups.inspect
when 'upload'
  theme = Theme.new
  theme.theme_fields << ThemeField.new('logo', ThemeField.types[:theme_upload_var], 1)
  theme.theme_fields << ThemeField.new('bg', ThemeField.types[:theme_var], 2)
  logo = ThemeSettingsManager.create('logo', 'logo', types[:upload], theme)
  none = ThemeSettingsManager.create('bg', 'bg', types[:upload], theme)
  puts [logo.class.name, logo.value, logo.default, logo.value_for_editing, logo.type_name, logo.type].inspect
  puts [none.value, none.default, none.default_value].inspect
  logo.value = '/uploads/banner.png'
  puts logo.value, theme.theme_settings.map(&:value).inspect
  logo.value = 'https://cdn.example.com/uploads/logo.png'
  puts logo.value, theme.theme_settings.map(&:value).inspect
  logo.value = '/uploads/unknown.png'
  puts logo.value.inspect, theme.theme_settings.map(&:value).inspect
  logo.value = ''
  puts logo.value.inspect
  logo.value = nil
  puts logo.value.inspect, theme.log
  puts ThemeSettingsManager.cast_row_value(theme.theme_settings.first).inspect
when 'checks'
  theme = Theme.new
  [{}, { min: 1 }, { max: 2.5 }, { min: -Float::INFINITY, max: Float::INFINITY }, { min: '1', max: nil },
   { min: 0, max: 100 }].each do |opts|
    setting = ThemeSettingsManager.create('n', 1, types[:integer], theme, opts)
    puts [setting.has_min?, setting.has_max?].inspect
  end
  ['{"type":"object","title":"Links"}', '[1]', nil].each do |schema|
    setting = ThemeSettingsManager.create('s', '', types[:string], theme, json_schema: schema)
    puts setting.json_schema.inspect
  end
  puts ThemeSettingsManager.cast('raw'), ThemeSettingsManager::Bool.cast('false'), ThemeSettingsManager::Bool.cast(true)
  puts ThemeSettingsManager::Integer.cast('12abc'), ThemeSettingsManager::Float.cast('1.5e1x')
  puts ThemeSettingsManager.types.equal?(types), 'ThemeSettingsManager::Enum'.constantize.name, 'A::B::C'.demodulize
end
