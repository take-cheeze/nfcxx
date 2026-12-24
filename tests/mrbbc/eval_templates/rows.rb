# The string that mini_sql evaluates for each list of columns (scripts/mrbbc-eval-units.rb's ROW_READER), of columns no unit has, and a
# string evaluated in the singleton class of a named class (a unit with 'sclass'). Given an argument, a string that is neither.
class Result
  def initialize(fields, rows)
    @fields = fields
    @rows = rows
  end
  attr_reader :fields

  def getvalue(row, column) = @rows[row][column]
end

module Loud
  def name = super.upcase
end

def reader(result, extra = '')
  fields = result.fields
  Class.new do
    attr_accessor(*fields)

    instance_eval <<~RUBY
      def materialize(pg_result, index)
        r = self.new
        #{col = -1; fields.map { |f| "r.#{f} = pg_result.getvalue(index, #{col += 1})" }.join("; ")}#{extra}
        r
      end
    RUBY
  end
end

people = Result.new(%w[id name], [[1, 'ann'], [2, 'bob']])
r = reader(people)
one = r.materialize(people, 1)
p one.id, one.name, r.materialize(people, 0).name, one.class.equal?(r)
loud = Class.new(r) { include Loud }.materialize(people, 0)
p loud.name, loud.id
p reader(Result.new(%w[value], [[:v]])).materialize(Result.new(%w[value], [[:v]]), 0).value

class Shop
end
Shop.singleton_class.class_eval("class << self; def level = :meta; end; def open = [:open, self]; self")
p Shop.open, Shop.singleton_class.level
p Shop.respond_to?(:level)

begin
  reader(people, '; r.id = 0') if ARGV[0]
rescue NotImplementedError
  puts 'refused'
end
