# define_method of a block value that is nil: CRuby's ArgumentError
class Empty
  def self.make(name, &body)
    define_method(name, &body)
  end
end
Empty.make(:x)
