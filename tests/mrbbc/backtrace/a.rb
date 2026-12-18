class Base
  def run(x)
    helper(x)
  end
end

class Job < Base
  def helper(x)
    [x].each do |v|
      Job.build(v)
    end
  end

  def self.build(v)
    [v, nil].last[:name]
  end
end

module Util
  def self.go(job)
    job.run(1)
  end
end
