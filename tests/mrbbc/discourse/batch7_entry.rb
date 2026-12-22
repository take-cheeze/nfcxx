# Entry point for tests/bc2cpp/mrbbc_discourse_batch7.rb: the pinned json_api_kit/adapters/active_record pagination/paginator*,
# empty_page, around, row, order/position, page/window, page/per_owner, page/requested/{after,before,first,around} and
# query/collection, with batch7_fixtures.rb.
#
#   GROUP  one of paginator, around, requested, window, query
A = JsonApiKit::Adapters::ActiveRecord
P = A::Pagination
G = A::Page

def attempt
  yield
rescue StandardError => e
  "#{e.class}: #{e.message}"
end

def show(page) = [page.rows.map { |r| r.respond_to?(:record) ? r.record : r }, page.next&.to_s, page.previous&.to_s].inspect

SCOPE = (1..9).to_a
ASC = P::Order.new
DESC = P::Order.new(true)

def cursor_at(value, order) = P::Cursor.new([order.digest, 0, value])

case ARGV[0]
when 'paginator'
  puts show(P::Paginator.for(SCOPE, order: ASC, size: 3))
  puts show(P::Paginator.for(SCOPE, order: ASC, size: 3, after: cursor_at(3, ASC)))
  puts show(P::Paginator.for(SCOPE, order: ASC, size: 3, after: cursor_at(7, ASC)))
  puts show(P::Paginator.for(SCOPE, order: ASC, size: 3, before: cursor_at(7, ASC)))
  puts show(P::Paginator.for(SCOPE, order: ASC, size: 3, before: cursor_at(2, ASC)))
  puts show(P::Paginator.for(SCOPE, order: DESC, size: 4, after: cursor_at(6, DESC)))
  puts show(P::Paginator.for([], order: ASC, size: 3))
  puts P::Paginator.for(SCOPE, order: ASC, size: 3).class.name, P::Paginator.for(SCOPE, order: ASC, size: 3, before: cursor_at(5, ASC)).class.name
  puts attempt { P::Paginator.for(SCOPE, order: ASC, size: 3, after: cursor_at(1, ASC), before: cursor_at(5, ASC)) }
  puts attempt { P::Paginator.for(SCOPE, order: ASC, size: 3, after: P::Cursor.new(['other', 0, 1])) }
  puts attempt { P::Paginator.for(SCOPE, order: ASC, size: 3, after: P::Cursor.new([ASC.digest, 0, 1, 2])) }
  puts attempt { P::Paginator.for(SCOPE, order: ASC, size: 3, after: P::Cursor.new([ASC.digest, 4, 1])) }
when 'around'
  row = P::Row.new(record: 5, segment: ASC.segment)
  puts row.position.values.inspect, row.cursor.to_s, row.position.equal?(row.position)
  around = P::Around.new(SCOPE, order: ASC, row: row, before: 2, after: 2)
  puts show(around)
  puts show(P::Around.new(SCOPE, order: ASC, row: row, before: 2, after: 2, include_row: false))
  puts show(P::Around.new(SCOPE, order: ASC, row: P::Row.new(record: 1, segment: ASC.segment), before: 3, after: 1))
  puts show(P::Around.new(SCOPE, order: ASC, row: P::Row.new(record: 9, segment: ASC.segment), before: 1, after: 3))
  puts show(P::EmptyPage.new)
when 'requested'
  limits = FixtureLimits.new
  puts show(G::Requested::First.new.paginate(SCOPE, order: ASC, limits: limits))
  puts show(G::Requested::First.new(size: 2).paginate(SCOPE, order: ASC, limits: limits))
  puts show(G::Requested::After.new(cursor_at(4, ASC)).paginate(SCOPE, order: ASC, limits: limits))
  puts show(G::Requested::After.new(cursor_at(4, ASC), size: 1).paginate(SCOPE, order: ASC, limits: limits))
  puts show(G::Requested::Before.new(cursor_at(4, ASC), size: 2).paginate(SCOPE, order: ASC, limits: limits))
  found = P::Row.new(record: 5, segment: ASC.segment)
  five = FixtureAnchoring.new(5)
  missing = FixtureAnchoring.new(9)
  bare = FixtureAnchoring.new(nil)
  anchors = FixtureAnchors.new({ five => found })
  puts show(G::Requested::Around.new(five, size: 3, before_size: 1, after_size: 1).paginate(SCOPE, order: ASC, limits: limits, anchors: anchors))
  puts show(G::Requested::Around.new(five, size: 5, include_anchor: false).paginate(SCOPE, order: ASC, limits: limits, anchors: anchors))
  puts show(G::Requested::Around.new(five, size: 4).paginate(SCOPE, order: ASC, limits: limits, anchors: anchors))
  puts G::Requested::Around.new(missing, size: 2).paginate(SCOPE, order: ASC, limits: limits, anchors: anchors).class.name
  puts show(G::Requested::Around.new(bare, size: 2).paginate(SCOPE, order: ASC, limits: limits, anchors: anchors))
when 'window'
  window = G::Window.new(page_size: 5)
  puts window.before, window.after
  puts G::Window.new(page_size: 5, include_anchor: false).after
  puts G::Window.new(page_size: 5, before: 2).after, G::Window.new(page_size: 5, before: '3').before
  puts G::Window.new(page_size: 5, before: 1, after: 4).after
  row = P::Row.new(record: 4, segment: ASC.segment)
  puts show(G::Window.new(page_size: 5).paginate(SCOPE, order: ASC, row: row))
  puts show(G::Window.new(page_size: 5, before: 1, after: 1, include_anchor: false).paginate(SCOPE, order: ASC, row: row))
  puts G::PerOwner.new(:owner_id).paginate(SCOPE, order: ASC, limits: FixtureLimits.new).args.inspect
  puts G::PerOwner.new(:team_id).paginate([1], order: DESC, limits: FixtureLimits.new).args.inspect
when 'query'
  query = A::Query::Collection.new(P::Paginator.for(SCOPE, order: ASC, size: 3, after: cursor_at(3, ASC)))
  puts query.next, query.previous, query.pages.to_a.inspect
  last = A::Query::Collection.new(P::Paginator.for(SCOPE, order: ASC, size: 3))
  puts last.next, last.previous.inspect, last.pages.to_a.inspect
  puts A::Query::Collection.new(P::EmptyPage.new).pages.to_a.inspect
end
