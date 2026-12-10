# Entry point for tests/bc2cpp/mrbbc_discourse_json_api_kit.rb: the pinned lib/json_api_kit Name kinds and the
# VersionChange declarations, name changes, converters and existing values, with the ActiveSupport stand-ins of
# active_support_prelude.rb and json_api_kit_fixtures.rb.
#
#   GROUP   one of names, declare, changes, convert, existing
include JsonApiKit
VC = VersionChange

def name_of(n) = n.respond_to?(:type) ? "#{n.class.name.split('::').last}(#{n.value}@#{n.type})" : "#{n.class.name.split('::').last}(#{n.value})"

def change_of(c)
  kind = c.class.name.split('::').last
  case c
  when VC::Rename then "#{kind} #{name_of(c.from)}->#{name_of(c.to)}"
  when VC::Merge then "#{kind} #{c.from.map { name_of(it) }.join('+')}->#{name_of(c.to)}"
  when VC::Split then "#{kind} #{name_of(c.from)}->#{c.to.map { name_of(it) }.join('+')}"
  when VC::TypeRename then "#{kind} #{c.from.value}->#{c.to.value}"
  else "#{kind} #{name_of(c.name)}"
  end
end

def attempt
  yield
rescue StandardError => e
  "#{e.class.name.split('::').last}: #{e.message}"
end

def field(value, type = 'topics') = Name::Field.new(value: value, type: type)

case ARGV[0]
when 'names'
  f = field('title')
  puts name_of(f), f.to_s, name_of(f.convert(&:upcase)), name_of(f.convert_type { "#{it}_v2" })
  puts name_of(f.convert { it + '_x' }), f == field('title'), f == field('title', 'posts'), f.eql?(field('title'))
  t = Name::Type.new(value: 'topic')
  puts name_of(t.convert(&:upcase)), name_of(t.convert_type(&:upcase)), t.to_s
  m = Name::Member.new(value: 'id')
  puts name_of(m.convert { 'uuid' }), name_of(m.convert_type { 'never' })
  [Name::Filter, Name::Sort, Name::Anchor, Name::Relationship].each do |kind|
    n = kind.new(value: 'created_at', type: 'posts')
    puts "#{name_of(n)} #{name_of(n.convert { it.sub('_at', '') })} #{n.to_h.keys.inspect} #{Name::ResourceScope === n}"
  end
  puts VC::Declaration::DERIVED_FROM_AN_ATTRIBUTE.map(&:name).join(','), VC::Declaration::DERIVED_FROM_AN_ATTRIBUTE.frozen?
when 'declare'
  up = ->(v) { v.to_s.upcase }
  down = ->(v) { v.to_s.downcase }
  [
    -> { VC::Declaration::RenamedAttribute.new('topics', from: :title, to: :name) },
    -> { VC::Declaration::RenamedAttribute.new(:posts, from: 'raw', to: 'body', up: up, down: down) },
    -> { VC::Declaration::RenamedAttribute.new(:posts, from: 'raw', to: 'body', up: up) },
    -> { VC::Declaration::RenamedName.new('topics', [Name::Sort], from: :created, to: :created_at) },
    -> { VC::Declaration::RenamedName.new('topics', [Name::Relationship, Name::Field], from: :user, to: :author) },
    -> { VC::Declaration::MergedAttributes.new('users', from: %i[first last], to: :full, up: ->(a, b) { "#{a} #{b}" }, down: ->(f) { f.split }) },
    -> { VC::Declaration::MergedAttributes.new('users', from: :first, to: :full, up: up, down: down) },
    -> { VC::Declaration::MergedAttributes.new('users', from: %i[a b], to: :c, up: up, down: down) },
    -> { VC::Declaration::SplitAttribute.new('users', from: :full, to: %i[first last], up: ->(f) { f.split }, down: ->(a, b) { "#{a} #{b}" }) },
    -> { VC::Declaration::SplitAttribute.new('users', from: %i[a b], to: %i[c d], up: up, down: down) },
    -> { VC::Declaration::SplitAttribute.new('users', from: :a, to: :b, up: up, down: down) },
    -> { VC::Declaration::SplitAttribute.new('users', from: :a, to: %w[b b], up: up, down: down) },
    -> { VC::Declaration::SplitAttribute.new('users', from: nil, to: %w[b c], up: up, down: down) },
    -> { VC::Declaration::RenamedAttribute.new('posts', from: 'raw', to: 'body', up: 42, down: down) },
    -> { VC::Declaration::RenamedAttribute.new('posts', from: 'raw', to: 'body', up: ->(a, b) { a }, down: down) },
  ].each do |make|
    puts attempt { make.call.transformations.map { change_of(it) }.join(' | ') }
  end
  begin
    VC::Declaration.new('t', from: :a, to: :b, up: up, down: down).transformations
  rescue NotImplementedError => e
    puts "#{e.class}: #{e.message}"
  end
when 'changes'
  title = VC::Declaration::RenamedAttribute.new('topics', from: :title, to: :name).transformations
  full = VC::Declaration::MergedAttributes.new('users', from: %i[first last], to: :full,
                                                        up: ->(a, b) { "#{a} #{b}" }, down: ->(f) { f.split(' ', 2) }).transformations
  t = VC::Transformations.new(title + full)
  t.verify!
  attrs = { field('title') => 'Hello', field('views') => 3 }
  current = t.current_values(attrs)
  puts current.map { |k, v| "#{name_of(k)}=#{v}" }.join(' ')
  puts t.previous_values(current).map { |k, v| "#{name_of(k)}=#{v}" }.join(' ')
  users = { field('first', 'users') => 'Ada', field('last', 'users') => 'Lovelace' }
  merged = t.current_values(users)
  puts merged.map { |k, v| "#{name_of(k)}=#{v}" }.join(' ')
  puts t.previous_values(merged).map { |k, v| "#{name_of(k)}=#{v}" }.join(' ')
  puts t.affects?(field('title')), t.affects?(field('name')), t.affects?(Name::Sort.new(value: 'title', type: 'topics'))
  puts t.current_names(field('title')).map { name_of(it) }.join(','), t.previous_names(field('full', 'users')).map { name_of(it) }.join(',')
  puts t.current_names(field('other')).map { name_of(it) }.join(','), change_of(VC::PassThrough.new(name: field('x')))
  twice = VC::Declaration::RenamedAttribute.new('topics', from: :title, to: :heading).transformations
  puts attempt { VC::Transformations.new(title + twice).verify! }
  into = VC::Declaration::RenamedAttribute.new('topics', from: :label, to: :name).transformations
  puts attempt { VC::Transformations.new(title + into).verify! }
  renames = VC::TypeRenames.new([VC::TypeRename.new(from: Name::Type.new(value: 'post'), to: Name::Type.new(value: 'reply'))])
  renames.verify!
  puts renames.current('post'), renames.previous('reply'), renames.current('topic'), renames.affects?(Name::Type.new(value: 'post'))
  split = VC::Declaration::SplitAttribute.new('users', from: :full, to: %i[first last], up: ->(f) { f.split(' ', 2) },
                                                       down: ->(a, b) { "#{a} #{b}" }).transformations.first
  puts split.current_pairs({ field('full', 'users') => 'Grace Hopper' }).map { |k, v| "#{name_of(k)}=#{v}" }.join(' ')
  puts split.previous_pairs({ field('first', 'users') => 'Grace' }).inspect
when 'convert'
  conv = VC::Converter.for(:up, ->(v) { Integer(v) }, from: [field('a')], to: [field('b')])
  puts conv.class.name, conv.call('12')
  failure = attempt { conv.call('x') }
  puts failure
  begin
    conv.call('x')
  rescue VC::Converter::Failure => e
    puts e.names.map { name_of(it) }.join(','), e.convert_names { [it.convert(&:upcase), it] }.message
  end
  tuple = VC::Converter.for(:down, ->(f) { f.split }, from: [field('full')], to: [field('first'), field('last')])
  puts tuple.class.name, tuple.call('Ada Lovelace').inspect, attempt { tuple.call('Ada') }, attempt { tuple.call('A B C') }
  one = VC::Converter.for(:up, ->(f) { f }, from: [field('full')], to: [field('first'), field('last')])
  puts attempt { one.call(nil) }
  begin
    tuple.call('Ada')
  rescue VC::Converter::Tuple::InvalidResult => e
    again = e.convert_names { [it.convert { 'renamed' }] }
    puts e.up?, again.class.name, again.names.map { name_of(it) }.join(','), again.message
  end
  puts attempt { VC::Converter.for(:up, :nope, from: [field('a')], to: [field('b')]) }
  puts attempt { VC::Converter.for(:up, ->(a, b) { a }, from: [field('a')], to: [field('b')]) }
  puts attempt { VC::Converter.for(:up, ->(*a) { a.size }, from: [field('a'), field('b')], to: [field('c')]).call(1, 2) }
  puts attempt { VC::Converter.for(:down, ->(a) { a }, from: [field('a'), field('b')], to: [field('c')]) }
when 'existing'
  # a change as VersionChange answers the calls ExistingValues::Previous makes, over one Transformations
  # the current values, as VersionChange's caller gives them: fetch of a name
  class Store
    def initialize(values) = @values = values
    def fetch(name) = @values.fetch(name)
  end

  class StubChange
    def initialize(transformations) = @t = transformations
    def affects?(name) = @t.affects?(name)
    def current_names(name) = @t.current_names(name)
    def previous_attributes(attributes) = @t.previous_values(attributes)
  end
  full = VC::Transformations.new(
    VC::Declaration::MergedAttributes.new('users', from: %i[first last], to: :full,
                                                   up: ->(a, b) { "#{a} #{b}" }, down: ->(f) { f.split(' ', 2) }).transformations,
  )
  bad = VC::Transformations.new(
    VC::Declaration::MergedAttributes.new('users', from: %i[first last], to: :full,
                                                   up: ->(a, b) { "#{a} #{b}" }, down: ->(f) { raise 'no' }).transformations,
  )
  current = Store.new({ field('full', 'users') => 'Ada Lovelace', field('age', 'users') => 36, field('tags', 'users') => ['a'] })
  change = StubChange.new(full)
  existing = ExistingValues.for([change], current: current)
  previous = ExistingValues::Previous.new(change, current: current)
  puts existing.after(change).equal?(current)
  puts previous.fetch(field('first', 'users')), previous.fetch(field('last', 'users')), previous.fetch(field('age', 'users'))
  tags = previous.fetch(field('tags', 'users'))
  puts tags.inspect
  puts attempt { ExistingValues::Previous.new(StubChange.new(bad), current: current).fetch(field('first', 'users')) }
  puts ExistingValues::None.after(change).equal?(ExistingValues::None), ExistingValues::None.fetch(:x) { 'fallback' }
  merge = full.current_names(field('first', 'users'))
  puts merge.map { name_of(it) }.join(',')
  m = VC::Declaration::MergedAttributes.new('users', from: %i[first last], to: :full,
                                                     up: ->(a, b) { "#{a} #{b}" }, down: ->(f) { f.split(' ', 2) }).transformations.first
  puts m.current_pairs({ field('first', 'users') => 'Alan' }, existing: previous).map { |k, v| "#{name_of(k)}=#{v}" }.join(' ')
  m2 = VC::Declaration::MergedAttributes.new('users', from: %i[first last], to: :full,
                                                      up: ->(a, b) { "#{a} #{b}" }, down: ->(f) { raise 'no' }).transformations.first
  puts attempt { m2.current_pairs({ field('first', 'users') => 'Alan' }, existing: current) }
  puts m.current_pairs({ field('first', 'users') => 'Alan', field('last', 'users') => 'Kay' }).map { |k, v| "#{name_of(k)}=#{v}" }.join(' ')
end
