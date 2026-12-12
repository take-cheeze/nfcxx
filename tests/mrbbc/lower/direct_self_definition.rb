class DirectSelfDefinition
  def self.calculate(value)
    value + 2
  end

  $direct_self_before = self.calculate(40)

  def self.replace
    def self.calculate(value)
      value + 3
    end
  end

  replace
  $direct_self_after = calculate(40)
end
[$direct_self_before, $direct_self_after]
