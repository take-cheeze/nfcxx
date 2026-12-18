# Entry point for tests/bc2cpp/mrbbc_discourse_rt.rb: the pinned request_tracker/rate_limiters/stack.rb, plaintext_mentions.rb,
# validators/email_address_validator.rb, site_settings/dependency_graph.rb and json_api_kit/api_version.rb, with the
# fixtures of rt_fixtures.rb.
#
#   GROUP   one of stack, mentions, email, settings
def attempt
  yield
rescue StandardError => e
  "#{e.class}: #{e.message}"
end

class FirstLimiter
  def initialize(request, cookie) = @active = request == :first
  def active? = @active
  def to_s = 'First'
end

class SecondLimiter
  def initialize(request, cookie) = @active = request == :second
  def active? = @active
  def to_s = 'Second'
end

class ThirdLimiter
  def initialize(request, cookie) = @active = cookie == :third
  def active? = @active
  def to_s = 'Third'
end

case ARGV[0]
when 'stack'
  stack = RequestTracker::RateLimiters::Stack.new
  puts stack.to_s.inspect
  stack.append(SecondLimiter)
  stack.prepend(FirstLimiter)
  stack.insert_after(SecondLimiter, ThirdLimiter)
  puts stack.to_s, stack.include?(ThirdLimiter), stack.include?(String)
  puts stack.active_rate_limiter(:first, nil).to_s, stack.active_rate_limiter(:second, nil).to_s
  puts stack.active_rate_limiter(:none, :third).to_s, stack.active_rate_limiter(:none, nil).inspect
  stack2 = RequestTracker::RateLimiters::Stack.new
  stack2.append(ThirdLimiter)
  stack2.insert_before(ThirdLimiter, FirstLimiter)
  puts stack2.to_s, stack2.size, stack2.first, stack2.map(&:to_s).inspect
  puts attempt { stack2.insert_before(SecondLimiter, FirstLimiter) }
  puts attempt { stack2.frobnicate }.split(' ').first
when 'mentions'
  ['hello @alice and @bob_smith!', 'mail me@alice.example or (@carol)', '@alice', 'a<b> & @alice "q"', '', nil,
   'x@alice @bob-smith. @Alice_', '@a @ab @a_'].each do |text|
    mentions = PlaintextMentions.new(text)
    puts mentions.usernames.inspect, mentions.render
  end
  known = PlaintextMentions.known_usernames(['@alice @dave', '@bob_smith @alice'])
  puts known.include?('alice'), known.include?('dave'), known.include?('bob_smith')
  puts PlaintextMentions.new('@alice @dave').render(known_usernames: %w[dave])
  SiteSetting.enable_mentions = false
  puts PlaintextMentions.new('@alice <hi>').render
  SiteSetting.enable_mentions = true
  SiteSetting.unicode_usernames = true
  puts PlaintextMentions.new('hi @alice and @bob_smith').usernames.inspect
when 'email'
  ['a@example.com', 'first.last+tag@sub.example.co.jp', 'no-at.example.com', '@example.com', 'a@', 'a..b@example.com',
   'a@exa mple.com', "#{'x' * 64}@example.com", "#{'x' * 65}@example.com", "a@#{'d' * 63}.#{'c' * 190}.com",
   '=?UTF-8?B?YQ==?=@example.com', 'broken@example.com', 'raise@example.com', 'encoded@example.com', nil, 12].each do |email|
    puts attempt { EmailAddressValidator.valid_value?(email) }.inspect
  end
  puts EmailAddressValidator.email_regex.source.size, EmailAddressValidator.encoded_word_regex.source
when 'settings'
  graph = SiteSettings::DependencyGraph.new
  graph['c'] = %w[a b]
  graph['b'] = ['a']
  graph['a'] = []
  graph['d'] = ['a']
  puts graph.order.inspect, graph['d'].inspect, graph.dependents(:a).inspect, graph.dependents('b').inspect
  puts graph.dependents('zzz').inspect, graph.reverse_dependencies.to_a.inspect
  graph.change_behavior('c', 'hidden')
  puts graph.behaviors.to_a.inspect, attempt { graph.change_behavior('c', :shown) }
  cyclic = SiteSettings::DependencyGraph.new('x' => ['y'], 'y' => ['z'], 'z' => ['x'], 'w' => [])
  puts attempt { cyclic.order }.inspect
  puts SiteSettings::DependencyGraph::CircularDependency.ancestors.include?(StandardError)
  scalar = SiteSettings::DependencyGraph.new('s' => :t, 'u' => nil)
  puts scalar.reverse_dependencies.to_a.inspect, scalar.dependents('t').inspect
  version = JsonApiKit::ApiVersion
  ok = version.parse('2025-02-28')
  puts ok.to_s, ok.future?, version.parse('2999-01-01').future?, version.parse('2026-12-18').future?
  puts version.parse('2024-02-29').to_s, ok == version.parse('2025-02-28'), ok.eql?(version.parse('2025-03-01'))
  puts ok < version.parse('2025-03-01'), ok > version.parse('2025-03-01'), ok.hash == version.parse('2025-02-28').hash
  puts (ok <=> 5).inspect, ok.between?(version.parse('2025-01-01'), version.parse('2025-12-31'))
  ['2025-2-28', '2025-02-30', '2023-02-29', 'tomorrow', '', "2025-02-28\n", '2025-13-01'].each do |raw|
    error = begin
      version.parse(raw)
      nil
    rescue StandardError => e
      e
    end
    puts error ? [error.class, error.title, error.detail, error.source.to_a.inspect, error.status].inspect : 'ok'
  end
  [version::Required.new('2025-01-01'), version::Unknown.new('2020-01-01'), version::InTheFuture.new('2026-12-18')].each do |error|
    puts [error.class, error.title, error.detail, error.source.to_a.inspect].inspect
  end
end
