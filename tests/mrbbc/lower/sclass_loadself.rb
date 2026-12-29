class Box
  class << self
    def self_cls
      42
    end
    $sc = self
  end
end

[$sc == Box.singleton_class, $sc.instance_methods(false).include?(:self_cls), Box.self_cls]
