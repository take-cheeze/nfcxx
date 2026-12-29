module UnrelatedMixin
  def marker
    :ok
  end
end

class Field
  attr_reader :id, :items

  def initialize(attrs)
    @id = attrs[:id]
    @items = []
  end

  def add_item(name, opts = {})
    @items << [name, opts[:label]]
  end

  def fmt(prefix:, sep: "-")
    "#{prefix}#{sep}#{@id}"
  end
end

host = Object.new.extend(UnrelatedMixin)
f = Field.new(id: "site_name")
f.add_item("light", label: "Light")
[host.marker, f.id, f.items, f.fmt(prefix: "p")]
