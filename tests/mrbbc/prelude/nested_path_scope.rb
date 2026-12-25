# frozen_string_literal: true

# The scope of `module A::B` written in another module's body: A is that module's own constant, an outer one or a top-level one
module AV
  class Template
    module Handlers
      X = 1
    end
  end
end
module AV
  module Template::Handlers
    class Raw
      def call = "raw"
    end
  end
end
module AV
  module Template::Handlers
    class Html < Raw
      def call = "h#{super}"
    end
    Y = Raw
    p X, Y
  end
end
p AV::Template::Handlers::Html.new.call
# a base of an outer scope, and one of its own name
class Outside
  KIND = :outside
end
module AV
  KIND = :av
  class Outside::Inner
    p KIND, Outside::KIND
  end
  module AV::More
    DEEP = 1
    p KIND, DEEP
    def self.kind = [KIND, DEEP]
  end
  class Template::Handlers::Html
    LAST = [Y, X] rescue p(:not_inherited)
    p KIND
    def kind = KIND
  end
end
p AV::More.kind, AV::Template::Handlers::Html.new.kind
