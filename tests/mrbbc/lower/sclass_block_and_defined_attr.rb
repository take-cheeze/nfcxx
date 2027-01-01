class CustomAttr
  def attr_reader(name)
    "custom_attr:#{name}"
  end

  def define_method(name, &blk)
    "custom_dm:#{name}"
  end
end

class Module
  def make_tag(x)
    "tag:#{x}"
  end
end

class Host
  @val = 42
  class << self
    n = :val
    attr_reader n

    %i[alpha beta].each do |m|
      define_method(m) { "dm:#{m}" }
    end

    $tags = []
    %i[p q].each do |m|
      $tags << make_tag(m)
    end
  end
end

[Host.val, Host.alpha, Host.beta, $tags.join(","), CustomAttr.new.attr_reader(:z), CustomAttr.new.define_method(:z) { 1 }]
