# Entry point for tests/bc2cpp/mrbbc_discourse_services.rb: the pinned lib/top_menu.rb, theme_metadata.rb,
# acl/permissions.rb, onebox/domain_checker.rb, markdown_endpoint/emoji_converter.rb and truncate_logs_formatter.rb, with the
# ActiveSupport stand-in (active_support_prelude.rb) and the SiteSetting/UpcomingChanges/Discourse/Emoji/ActiveSupport
# fixtures (services_fixtures.rb).
#
#   GROUP   one of menu, acl, domains, emoji, logs
def show(v)
  case v
  when nil then 'nil'
  when true, false then v.to_s
  when Integer then "i#{v}"
  when String then "s#{v.bytesize}:#{v}"
  when Symbol then "y#{v}"
  when Array then "[#{v.map { |x| show(x) }.join(',')}]"
  else "?#{v.class}"
  end
end

case ARGV[0]
when 'menu'
  [false, true, :unknown].each do |state|
    UpcomingChanges.set(state)
    puts [show(TopMenu.choices), show(TopMenu.crawler_homepage_choices), show(TopMenu.homepage_choices)].join(' ')
  end
  puts show(ThemeMetadata::OFFICIAL_THEMES), ThemeMetadata::OFFICIAL_THEMES.size
when 'acl'
  p1 = Acl::Permissions.new(:read, 'write', :read, 'owner')
  puts [show(p1.values), p1.values.frozen?, p1.frozen?, p1.respond_to?(:read), p1.respond_to?(:write), p1.respond_to?(:owner), p1.respond_to?(:admin),
        Acl::Permissions::OWNER].join(' ')
  puts show(Acl::Permissions.new.values)
  [['Bad'], ['1x'], ['ok', 'a-b'], ['values'], [''], ['_x'], ['read', 'read']].each do |names|
    Acl::Permissions.new(*names)
    puts "#{show(names)} ok"
  rescue ArgumentError => e
    puts "#{show(names)} #{e.class}: #{e.message}"
  end
when 'domains'
  [nil, '', 'example.com', 'Example.COM|bad.org', '|x.net|'].each do |setting|
    SiteSetting.set(:blocked_onebox_domains, setting)
    hosts = ['example.com', 'EXAMPLE.com', 'www.example.com', 'notexample.com', 'bad.org', 'a.b.bad.org', 'x.net', '', nil,
             :'bad.org']
    puts "#{show(setting)} #{hosts.map { |h| show(Onebox::DomainChecker.is_blocked?(h)) }.join(' ')}"
  end
when 'emoji'
  ['plain', ':smile: hi', ':thumbsup: and :+1: and :+1:t2:', ':parrot: :happy: :unknown:', ':denied: :heart:', '::',
   'a:smile:b:smile:c', nil, 42, ':smile', 'ab:heart:t3:'].each do |text|
    puts show(MarkdownEndpoint::EmojiConverter.convert(text))
  end
when 'logs'
  f = TruncateLogsFormatter.new(log_line_max_chars: 10)
  ['short', '0123456789', '0123456789a', "0123456789abc\n", "0123456789abc\n\n", "abc\n\n", "0123456789\r\n"].each do |m|
    puts show(f.call(m)), show(f.call('INFO', nil, 'prog', m))
  end
  puts f.is_a?(ActiveSupport::Logger::SimpleFormatter), f.is_a?(ActiveSupport::TaggedLogging::Formatter)
  puts show(TruncateLogsFormatter.new(log_line_max_chars: 0).call('x'))
end
