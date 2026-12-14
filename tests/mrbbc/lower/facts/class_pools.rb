class Item
  def val
    42
  end
end

CFG = Item.new

class Box
  def initialize
    @item = Item.new
    @list = [1]
    @str = "hi"
    @hsh = { a: 1 }
    @rng = 1..3
  end

  def run
    @item.val
    @list.push(2)
    @str.is_a?(Item)
    @hsh.nil?
    @rng.nil?
    CFG.val
  end
end

def make_item
  Item.new
end

Box.new.run
make_item.val
