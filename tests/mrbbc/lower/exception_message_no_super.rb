# Exception#message (and to_s) of an exception whose initialize never calls super: the class's name, read from the
# receiver's own register
class Bad < StandardError
  attr_reader :key

  def initialize(key, status:)
    @key = key
    @status = status
  end
end

class Plain < StandardError
  def initialize(key) = @key = key
end

def all
  out = [Bad.new('k', status: 1).message, Bad.new('k', status: 1).to_s, Plain.new(1).message]
  begin
    raise Bad.new('second', status: 403)
  rescue StandardError => e
    out << e.message << e.key
  end
  out
end

all
