class FreezeOverride
  def freeze
    7
  end
end
[FreezeOverride.new.freeze, [].freeze.frozen?, "x".freeze.frozen?]
