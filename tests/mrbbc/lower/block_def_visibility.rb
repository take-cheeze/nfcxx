module ConcernLike
  def class_methods(&blk)
    class_eval(&blk)
  end
end

class Host
  extend ConcernLike
  class_methods do
    def pub_m
      priv_m + 1
    end
    private
    def priv_m
      41
    end
  end
end

[Host.new.pub_m, Host.new.respond_to?(:priv_m), Host.new.respond_to?(:priv_m, true)]
