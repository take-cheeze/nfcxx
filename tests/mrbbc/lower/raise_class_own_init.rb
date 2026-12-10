# raise Klass and raise Klass, message of an exception class with its own initialize (a default detail passed to super,
# as JsonApiKit's NotFound and Forbidden have): the instance is made through that initialize
class NotFound < StandardError
  def initialize(detail = 'No record has this ID.')
    super
  end

  def status = '404'
end

class Quiet < StandardError
  attr_reader :quiet

  def initialize(*)
    @quiet = true
  end
end

r = []
begin
  raise NotFound
rescue NotFound => e
  r << [e.class.to_s, e.message, e.status]
end
begin
  raise NotFound, 'No topic 7.'
rescue StandardError => e
  r << [e.message, e.is_a?(NotFound)]
end
begin
  raise Quiet, 'ignored'
rescue Quiet => e
  r << [e.message, e.quiet]
end
r << nil.to_h
r
