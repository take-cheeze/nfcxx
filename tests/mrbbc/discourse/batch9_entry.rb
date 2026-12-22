# Entry point for tests/bc2cpp/mrbbc_discourse_batch9.rb: the pinned onebox/normalizer.rb, highlight_js.rb and
# faker/discourse.rb, with batch9_fixtures.rb.
#
#   GROUP  one of normalizer, highlight, faker;  ROOT  a scratch directory the driver prepared (assets/)
$root = ARGV[1]

def attempt
  yield
rescue StandardError => e
  "#{e.class}: #{e.message}"
end

class Fixed < Onebox::Normalizer
  def initialize(data) = @data = data
end

case ARGV[0]
when 'normalizer'
  n = Fixed.new({ title: ' A &amp; <b>B</b> ', width: '640px', url: '//x.test/a', image: 'http://i/1', tags: ['<i>a</i>', 'b'], empty: '' })
  puts n.title.inspect, n.get(:title, nil, false).inspect, n.get(:title, 3).inspect
  puts n.width.inspect, n.url.inspect, n.image.inspect, n.tags.inspect, n.empty.inspect, n.missing.inspect
  puts n.respond_to?(:title), n.respond_to?(:nope)
  puts n.get(:tags).inspect, n.get(:nothing).inspect
when 'highlight'
  puts HighlightJs.languages.inspect
  puts HighlightJs.bundle(%w[ruby missing go]).inspect
  puts HighlightJs.bundle([]).inspect
  puts HighlightJs.version('ruby|go').size, HighlightJs.version('ruby|go') == HighlightJs.version('ruby|go')
  puts HighlightJs.version('ruby') == HighlightJs.version('ruby|go')
  puts HighlightJs.cache.size, HighlightJs.cache['default'][:lang_string]
  puts HighlightJs.path
  puts HighlightJs::VERSION
when 'faker'
  puts Faker::Discourse.tag, Faker::Discourse.category, Faker::Discourse.group, Faker::Discourse.topic
  puts Faker::Discourse.superclass.name
end
