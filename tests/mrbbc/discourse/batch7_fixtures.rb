# Fixtures for tests/bc2cpp/mrbbc_discourse_batch7.rb: what the pinned JsonApiKit ActiveRecord adapter's Paginator (and Forwards and
# Backwards), EmptyPage, Around, Row, Order::Position, Page::Window, Page::PerOwner, Page::Requested::{After,Before,First,Around}
# and Query::Collection call outside themselves: the Adapter and Query bases, Page::Requested (the real one uses `it`), Cursor,
# an Order over a plain Array (ascending or descending, one segment), a Window that scans the Array, Limits and PagePerOwner.
module JsonApiKit
  class Adapter; end

  module Adapters
    class ActiveRecord < Adapter
      class Query
        attr_reader :page

        def initialize(page) = @page = page
      end

      module Page
        class Requested
          def initialize(size: nil)
            @size = size
          end

          private

          attr_reader :size
        end
      end

      module Pagination
        class Cursor
          attr_reader :values

          def initialize(values) = @values = values
          def to_s = "cursor(#{@values.join(',')})"
        end

        class Order
          Segment = Struct.new(:digest, :id, :keys) do
            def keyset = self
            def compatible_with?(values) = values.size == keys.size
            def position_of(record) = Order::Position.new(segment: self, values: [record])
          end

          attr_reader :digest

          def initialize(descending = false)
            @descending = descending
            @digest = 'ord'
            @segment = Segment.new(@digest, 0, [:id])
          end

          def descending? = @descending
          def reverse = Order.new(!@descending)
          def fetch(segment_id) = segment_id == 0 ? @segment : raise(KeyError, "no segment #{segment_id}")
          def segment = @segment
          def position(cursor) = Position.from(cursor, order: self)
        end

        # a Window over an Array of Integers: the records after the position in the order, at most size of them
        class Window
          def initialize(scope, order:, size:, after: nil)
            ordered = order.descending? ? scope.sort.reverse : scope.sort
            ordered = ordered.select { |v| order.descending? ? v < after.values.first : v > after.values.first } if after
            @truncated = ordered.size > size
            @rows = ordered.first(size).map { |record| Row.new(record: record, segment: order.segment) }
          end

          attr_reader :rows

          def truncated? = @truncated
        end

        class PagePerOwner
          attr_reader :args

          def initialize(scope, order:, size:, owner_key:)
            @args = [scope.size, order.digest, size, owner_key]
          end
        end
      end
    end
  end
end

class FixtureLimits
  def size(requested = nil) = requested || 3
end

class FixtureAnchoring
  def initialize(value) = @value = value
  def without_value? = @value.nil?
end

class FixtureAnchors
  def initialize(rows) = @rows = rows

  def locate(anchoring, scope:, order:)
    @rows[anchoring]
  end
end
