class MetaTapArity
  def run
    [1].tap(2) { |x| x }
  end
end
MetaTapArity.new.run
