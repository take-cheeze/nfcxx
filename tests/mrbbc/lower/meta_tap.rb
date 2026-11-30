class MetaTap
  def run
    [1, 2, 3].tap { |a| a.push(4) }
  end
end
[1.tap { |x| x + 1 }, "a".tap { |s| s + "b" }, MetaTap.new.run, [1].tap { |x| x }.equal?([1])]
