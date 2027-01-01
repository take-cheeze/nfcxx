module TagMixin
  def tag_name
    "tagged"
  end
end

module Service
  def self.fetch_val(x)
    x * 10
  end
end

class Worker
  attr_reader :step

  def initialize(step)
    @step = step
  end

  def compute_val(n)
    Service.fetch_val(n) + @step
  end
end

host = Object.new.extend(TagMixin)
w = Worker.new(7)
[host.tag_name, w.step, w.compute_val(4), Service.fetch_val(3)]
