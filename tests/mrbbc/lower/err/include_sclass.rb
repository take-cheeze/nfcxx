module M
  def hi; 1; end
end

class K
  class << self
    include M
  end
end
K.hi
