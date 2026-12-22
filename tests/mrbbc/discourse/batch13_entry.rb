# Entry point for tests/bc2cpp/mrbbc_discourse_batch13.rb: the pinned validators/emoji_picker_pinned_groups_validator.rb,
# integer_setting_validator.rb, stripped_length_validator.rb, censored_words_validator.rb, distributed_memoizer.rb,
# embed_mode_handler.rb, rate_limiter/limit_exceeded.rb and request_tracker/rate_limiters/base.rb, with batch13_fixtures.rb.
#
#   GROUP  one of emoji, integer, stripped, censored, memoize, embed, limit, base
def attempt
  yield
rescue StandardError, NotImplementedError => e
  "#{e.class}: #{e.message}"
end

class Request
  attr_reader :referer

  def initialize(referer) = @referer = referer
end

class Response
  attr_reader :headers

  def initialize = @headers = { 'X-Frame-Options' => 'DENY', 'A' => 'b' }
end

class Controller
  include EmbedModeHandler

  attr_reader :params, :request, :response, :embed_class

  def initialize(params, referer)
    @params = params
    @request = Request.new(referer)
    @response = Response.new
  end
end

class NamedLimiter < RequestTracker::RateLimiters::Base
  def rate_limit_key = "#{@request}:#{@cookie}"
end

case ARGV[0]
when 'emoji'
  v = EmojiPickerPinnedGroupsValidator.new
  puts v.valid_value?(''), v.valid_value?('smileys| food '), v.valid_value?('smileys|nope|  |junk')
  puts v.error_message
when 'integer'
  plain = IntegerSettingValidator.new
  puts plain.valid_value?('5'), plain.valid_value?('-1'), plain.valid_value?('abc'), plain.valid_value?('2000000001'), plain.valid_value?(7)
  puts plain.error_message
  only_min = IntegerSettingValidator.new(min: 10, hidden: true)
  puts only_min.valid_value?(9), only_min.valid_value?(10), only_min.error_message
  only_max = IntegerSettingValidator.new(max: 1_234_567, hidden: true)
  puts only_max.valid_value?(1_234_568), only_max.error_message
  none = IntegerSettingValidator.new(hidden: true)
  puts none.valid_value?(-5), none.error_message
when 'stripped'
  range = (3..10)
  ['', 'ab', 'abcdef', 'a' * 11, '<!-- hidden -->ab', ':smile::wave: hi', 'wait.....  ,,,,', '![pic](http://x) ok'].each do |value|
    record = Record.new
    StrippedLengthValidator.validate(record, :body, value, range)
    puts record.errors.list.inspect
    puts StrippedLengthValidator.get_sanitized_value(value).bytes.inspect
  end
  record = Record.new
  StrippedLengthValidator.validate(record, :body, '![pic](http://x) ok', range, strip_uploads: true)
  puts record.errors.list.inspect
  record = Record.new
  StrippedLengthValidator.new(in: -> { 2..3 }).validate_each(record, :title, 'abcd')
  StrippedLengthValidator.new(in: -> { 1..1 }).validate_each(record, :name, 'x')
  puts record.errors.list.inspect
when 'censored'
  v = CensoredWordsValidator.new
  ['fine text', 'DARN it, darn and Heck', 'heckheck'].each do |value|
    record = Record.new
    v.validate_each(record, :title, value)
    puts record.errors.list.inspect
  end
  WordWatcher.words = []
  record = Record.new
  v.validate_each(record, :title, 'darn')
  puts record.errors.list.inspect
when 'memoize'
  calls = 0
  first = DistributedMemoizer.memoize('k', 30) { calls += 1; "v#{calls}" }
  second = DistributedMemoizer.memoize('k', 30) { calls += 1; "v#{calls}" }
  third = DistributedMemoizer.memoize('other') { calls += 1; "v#{calls}" }
  puts first, second, third, calls
  puts Discourse.redis.log.inspect, DistributedMutex::LOG.inspect
  puts DistributedMemoizer.redis_key('x'), DistributedMemoizer.redis_lock_key('x'), DistributedMemoizer::MAX_WAIT
when 'embed'
  c = Controller.new({ embed_mode: '1', class_name: 'dark theme' }, 'https://ok.example/')
  puts c.embed_mode_allowed?, c.set_embed_class.inspect, c.embed_class.inspect
  SiteSetting.set(:full, true)
  puts c.embed_mode_allowed?
  c = Controller.new({ embed_mode: '1', class_name: 'dark theme' }, 'https://ok.example/')
  puts c.embed_mode_allowed?, c.embed_mode_allowed?, c.set_embed_class, c.embed_class
  c.allow_embed_mode
  puts c.response.headers.to_a.inspect
  bad = Controller.new({ embed_mode: '1', class_name: 'a<b' }, 'https://no.example/')
  puts bad.embed_mode_allowed?, bad.set_embed_class.inspect
  bad.allow_embed_mode
  puts bad.response.headers.size
  SiteSetting.set(:any, true)
  any = Controller.new({ embed_mode: '1', class_name: 'a<b' }, 'https://no.example/')
  puts any.embed_mode_allowed?, any.set_embed_class.inspect
  puts Controller.new({}, '').embed_mode_allowed?
when 'limit'
  [1, 3, 45, 60, 1800, 3600, 7200].each { |n| puts RateLimiter.time_left(n) }
  plain = RateLimiter::LimitExceeded.new(90)
  puts plain.type.inspect, plain.available_in, plain.error_code.inspect, plain.time_left, plain.description
  typed = RateLimiter::LimitExceeded.new(2, 'topic-create', 'E')
  puts typed.description, typed.error_code
  puts attempt { raise typed }.split(':').first, typed.is_a?(StandardError)
when 'base'
  limiter = NamedLimiter.new('req', 'cookie')
  puts limiter.rate_limit_key, limiter.error_code_identifier
  puts attempt { limiter.active? }
  puts attempt { limiter.rate_limit_globally? }
  puts attempt { RequestTracker::RateLimiters::Base.new(1, 2).rate_limit_key }
end
