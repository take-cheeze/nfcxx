class Item
  def initialize(n)
    @n = n
  end

  def val
    @n + 1
  end
end

CFG = Item.new(40)

class Box
  def initialize
    @item = Item.new(10)
    @list = [1, 2]
    @str = "hi"
    @hsh = { a: 1 }
    @rng = 1..3
  end

  def run
    @list.push(3)
    [@item.val, @list.size, @str.is_a?(Item), @hsh.nil?, @rng.nil?, CFG.val]
  end
end

def make_item(n)
  Item.new(n)
end

[Box.new.run, make_item(5).val]
