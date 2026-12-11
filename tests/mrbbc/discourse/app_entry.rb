# Entry point for tests/bc2cpp/mrbbc_discourse_app.rb: the pinned lib/wizard/field.rb, navigation_destination.rb,
# discourse_event.rb, configurable_urls.rb, onebox/movie.rb, email_backup_token.rb, i18n/i18n_interpolation_keys_finder.rb,
# route_format.rb, second_factor/bad_challenge.rb and acl/mixed_target_error.rb, with the fixtures of app_fixtures.rb.
#
#   GROUP   one of wizard, nav, events, misc
def attempt
  yield
rescue StandardError => e
  "#{e.class}: #{e.message}"
end

case ARGV[0]
when 'wizard'
  field = Wizard::Field.new(id: 'site_name', type: 'text', required: 1, value: 'Forum')
  puts [field.id, field.type, field.required, field.value, field.choices.size].inspect
  blank = Wizard::Field.new(nil)
  puts [blank.id, blank.required, blank.choices].inspect
  a = field.add_choice('light', label: 'Light', data: { color: '#fff' }, extra_label: 'default')
  b = field.add_choice('dark')
  puts [a.id, a.label, a.data, a.extra_label, a.field.equal?(field)].inspect
  puts [b.id, b.label, b.data, b.field.id].inspect, field.choices.map(&:id).inspect
  field.step = :basics
  puts field.step.inspect
when 'nav'
  dest = NavigationDestination.new(id: :users, path: '/admin/users', title: 'nav.users', description: 'nav.users_desc',
                                   keywords: %w[People Members]) { |guardian| guardian == :admin }
  puts dest.id.inspect, dest.path, dest.available?(:admin), dest.available?(:anon)
  puts dest.search_text, dest.to_h.inspect
  plain = NavigationDestination.new(id: :about, path: '/about', title: 't', description: 'd') { true }
  puts plain.search_text, plain.available?(nil)
  ['admin', '//evil', '/a b', '/ok_path-2/x', '/forum/x?y=1'].each do |path|
    puts attempt { NavigationDestination.new(id: :x, path: path, title: 't', description: 'd') { true }.path }
  end
  puts attempt { NavigationDestination.new(id: :x, path: '/x', title: 't', description: 'd') }
when 'events'
  seen = []
  first = ->(*args, **kw) { seen << "first #{args.inspect} #{kw.inspect}" }
  DiscourseEvent.on(:topic_created, &first)
  DiscourseEvent.on(:topic_created) { |topic, user| seen << "second #{topic} #{user.inspect}" }
  DiscourseEvent.trigger(:topic_created, 'Hello', 'ada')
  DiscourseEvent.trigger(:topic_created, 'Kw', reason: :test)
  DiscourseEvent.trigger(:nothing_listens, 1)
  puts seen
  seen.clear
  DiscourseEvent.off(:topic_created, &first)
  DiscourseEvent.trigger(:topic_created, 'After off')
  puts seen, DiscourseEvent.events[:topic_created].size
  puts attempt { DiscourseEvent.off(:topic_created) }
  DiscourseEvent.on(:boom) { raise ArgumentError, 'handler failed' }
  DiscourseEvent.on(:boom) { seen << 'after boom' }
  puts attempt { DiscourseEvent.trigger(:boom) }
  DiscourseEvent.trigger(:boom, continue_on_error: true)
  puts seen
  DiscourseEvent.on(:user_badge_removed) { nil }
  DiscourseEvent.on(:post_notification_alert) { nil }
  puts Discourse.log
  DiscourseEvent.all_off(:boom)
  puts DiscourseEvent.events.key?(:boom), DiscourseEvent.events.keys.inspect
when 'misc'
  host = Object.new.extend(ConfigurableUrls)
  [nil, '', 'https://example.com/faq'].each do |url|
    SiteSetting.set(:faq_url, url)
    puts host.faq_path
  end
  puts host.tos_url, host.privacy_policy_url.inspect
  movie = Onebox::Movie.new('name' => 'Film', 'image' => 'poster.png', 'description' => 'A film',
                            'aggregateRating' => { 'ratingValue' => 8.5 }, 'genre' => %w[Drama Comedy])
  puts movie.to_h.inspect
  puts Onebox::Movie.new({ 'aggregateRating' => nil }).to_h.inspect, Onebox::Movie.new({}).rating.inspect
  token = EmailBackupToken.set(7)
  puts token, EmailBackupToken.key(7), EmailBackupToken.get(7)
  puts EmailBackupToken.compare(7, token), EmailBackupToken.compare(7, EmailBackupToken.get(7)), EmailBackupToken.del(7)
  puts EmailBackupToken.get(7).inspect, EmailBackupToken.del(7), EmailBackupToken.generate
  ['Hello %{name}, you have %{count|items}', '%<total>.2f of %<max>d and %% left', '{{legacy}} and %{name} and {{legacy}}',
   'none here', '%{a}%{b}%{a}', nil, 42].each do |text|
    puts I18nInterpolationKeysFinder.find(text).inspect
  end
  ['ada', 'ada.lovelace', 'a%20b', 'no/slash', ''].each { |name| puts name.match?(/\A#{RouteFormat.username}\z/) }
  ['site-2024.sql.gz', 'backup.tar.gz', 'b.TGZ', 'x.zip', 'evil/../x.tgz'].each do |name|
    m = RouteFormat.backup.match(name)
    puts m ? "#{m[0]} #{m[1]}" : 'no'
  end
  begin
    raise SecondFactor::BadChallenge.new('second_factor.bad_challenge', status_code: 403)
  rescue StandardError => e
    puts e.class, e.error_translation_key, e.status_code, e.message
  end
  puts attempt { raise Acl::MixedTargetError, 'mixed' }, Acl::MixedTargetError.superclass
end
