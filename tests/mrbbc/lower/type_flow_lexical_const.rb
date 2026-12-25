# A constant several scopes define reads as the one of the innermost scope the source nests the read in.
class Route
  def self.kind = :top
  def kind = :top
end
module Save
  class Route
    def self.kind = :save
    def kind = :save
  end
  class Car
    def route = Route.new.kind
    def kinds = [Route.kind, ::Route.kind, Save::Route.kind]
  end
  module Deep
    class Route
      def self.kind = :deep
      def kind = :deep
    end
    class Use
      def route = Route.new.kind
      def kinds = [Route.kind, Save::Route.kind, Deep::Route.kind]
    end
  end
end
module Game
  class Route
    def self.kind = :game
    def kind = :game
  end
  class Use
    def route = Route.new.kind
    def each = [1].map { Route.kind }
  end
end
# a module of the name in another scope, and a class a constant path defines
module Game
  module Car
    def self.kind = :game_car
  end
  class Use
    def car = Car.kind
  end
end
module Save
  class Car
    def self.kind = :save_car
  end
  class Use
    def car = Car.kind
    def lot = Lot.kind
  end
  class Lot
    def self.kind = :save_lot
  end
end
class Game::Lot
  def self.kind = :game_lot
end
module Game
  class Use
    def lot = Lot.kind
  end
end
# a scope a constant path names is not inside the path's base
class Save::Late
  def route = Route.new.kind
  def kind = Route.kind
end
# an enclosing scope's before an ancestor's member
class Base
  class Part
    def self.kind = :base_part
  end
end
module Other
  class Part
    def self.kind = :other_part
  end
  class Sub2 < Base
    def kind = Part.kind
  end
end
out = [Save::Car.new.route, Save::Car.new.kinds, Save::Deep::Use.new.route, Save::Deep::Use.new.kinds]
out << Game::Use.new.route << Game::Use.new.each << Save::Late.new.route << Save::Late.new.kind
out << Route.new.kind << Other::Sub2.new.kind << Game::Use.new.car << Save::Use.new.car << Save::Use.new.lot << Game::Use.new.lot
out
