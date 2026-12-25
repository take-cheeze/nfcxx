# A superclass named through its module (`class Look < Game::Picture`): the class is known, so the type flow stays on
module Game
  class Picture
    def initialize(x)
      @x = x
    end

    def at
      @x + kind
    end

    def kind
      1
    end
  end

  module Extra
    class Look < Game::Picture
      def kind
        super + 10
      end
    end
  end
end

# The head's nearest module is another one of the name: its constant is not the outer module's
module Other
  module Deep
    class Base
      def who
        "Other::Deep"
      end
    end
  end

  class Leaf < Deep::Base
  end
end

module Deep
  class Base
    def who
      "Deep"
    end
  end
end

class Top < Deep::Base
end

[Game::Picture.new(1).at, Game::Extra::Look.new(2).at, Game::Extra::Look.superclass.to_s, Other::Leaf.new.who, Top.new.who].inspect
