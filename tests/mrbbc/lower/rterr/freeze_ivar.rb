class FrozenObject
  def change
    @x = 1
  end
end
x = FrozenObject.new.freeze
x.change
