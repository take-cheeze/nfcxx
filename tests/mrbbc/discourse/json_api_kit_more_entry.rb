# Entry point for tests/bc2cpp/mrbbc_discourse_json_api_kit_more.rb: 20 more pinned JsonApiKit files, with the fixtures of
# json_api_kit_more_fixtures.rb.
#
#   GROUP   one of errors, request, paging, misc
def attempt
  yield
rescue StandardError => e
  "#{e.class}: #{e.message}"
end

def show(error)
  [error.class.name, error.status, error.title, error.detail, error.source, error.type, error.meta, error.message,
   error.is_a?(JsonApiKit::Error), error.is_a?(StandardError)].inspect
end

kit = JsonApiKit
case ARGV[0]
when 'errors'
  puts show(kit::BadRequest.new('Missing data.'))
  puts show(kit::NotAcceptable.new('Use JSON:API.'))
  puts show(kit::UnsupportedMediaType.new('text/plain'))
  puts show(kit::Forbidden.new), show(kit::Forbidden.new('Staff only.'))
  puts show(kit::InternalServerError.new), show(kit::NotFound.new), show(kit::NotFound.new('No topic 7.'))
  base = kit::Error.new('Plain.')
  puts [base.detail, base.title, base.source, base.type, base.meta, base.respond_to?(:status)].inspect
  puts attempt { raise kit::NotFound }
  puts attempt { raise kit::Forbidden, 'Nope.' }
  refusals = [kit::BadRequest.new('Bad sort.'), kit::NotFound.new]
  invalid = kit::Request::Invalid.new(refusals)
  puts invalid.message, invalid.refusals.map(&:status).inspect, invalid.class.ancestors.include?(StandardError)
  puts attempt { raise kit::Request::Invalid.new([kit::Forbidden.new]) }
when 'request'
  name = kit::Request::ParameterName.new(:page, 'size')
  puts name.to_s, name.family.to_s, name.member(:after).to_s, name.member(:x).member(3).to_s
  puts kit::Request::ParameterName.new('filter').to_s, kit::Request::ParameterName.new.to_s.inspect
  sets = kit::Request::Fieldsets.parse({ 'topics' => 'title,posts_count', 'users' => %w[name], 'posts' => '',
                                         'tags' => 5 })
  attrs = { 'title' => 'Hi', 'posts_count' => 3, 'name' => 'ada', 'views' => 9 }
  puts sets.keep('topics', attrs).inspect, sets.keep('users', attrs).inspect, sets.keep('posts', attrs).inspect
  puts sets.keep('tags', attrs).inspect, sets.keep('other', attrs).inspect
  one = kit::Request::Fieldsets::Fieldset.parse('a,,b,')
  puts one.names.inspect, kit::Request::Fieldsets::Fieldset.parse(%i[x y]).names.inspect
  puts kit::Request::Fieldsets::Fieldset.parse(nil).inspect, kit::Request::Fieldsets::Fieldset::All.keep(attrs).size
  puts kit::Request::Fieldsets.parse(nil).keep('x', attrs).size
when 'paging'
  puts kit::Pagination::Profile::URL, kit::Pagination::Profile::MAX_SIZE, kit::Pagination::Profile::RANGE_UNSUPPORTED
  puts kit::Pagination::Profile::MEDIA_TYPE
  [{ id: 3 }, { 'created_at' => [1, 2] }, [[:slug, nil]], nil, {}, [:name, 'x']].each do |anchor|
    a = kit::Anchoring.for(anchor)
    puts a.nil? ? 'none' : [a.name, a.value, a.single_value?, a.without_value?].inspect
  end
  records = [1, 2]
  linkage = kit::Linkage.new(records, filtering: { status: 'open' })
  puts [linkage.records, linkage.filtering, linkage.pages].inspect
  puts linkage.filtered_like?(kit::Linkage.new([], filtering: { status: 'open' })),
       linkage.filtered_like?(kit::Linkage.new(records))
when 'misc'
  step = kit::RelationshipPaths::Step.new(name: 'posts', next_position: 2)
  puts step.inspect, step.name, step.next_position, step == kit::RelationshipPaths::Step.new('posts', 2)
  filters = kit::VersionChange::RemovedFilters.new([Removal.new('topics', 'closed'), Removal.new('users', 'staff'),
                                                     Removal.new('topics', 'pinned')])
  seen = []
  filters.each_for('topics') { |f| seen << f.name }
  filters.each_for('posts') { |f| seen << f.name }
  sorts = kit::VersionChange::RemovedSorts.new([Removal.new('posts', 'score')])
  sorts.each_for('posts') { |s| seen << "sort #{s.name}" }
  sorts.each_for('users') { |s| seen << s.name }
  puts seen.inspect
  per_record = kit::Declarations::Readable.for(->(_guardian, _record) { true })
  per_user = kit::Declarations::Readable.for(kit::Declarations::Readable::ALWAYS)
  puts per_record.kind, per_user.kind, kit::Declarations::Readable::ALWAYS.call(nil)
  urls = kit::Urls.new(base: 'https://forum.example/api', current: '/api/topics', parameters: { 'sort' => '-id' })
  puts urls.current.to_s
  record_url = urls.for(Record.new(nil, 'topics', 7))
  puts record_url.to_s, record_url.relationship('last_poster').to_s
  puts record_url.related('category_group', parameters: { 'x' => 1 }).to_s
  puts urls.for(Record.new('chat', 'channels', nil)).to_s
end
