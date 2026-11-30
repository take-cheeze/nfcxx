class TapBreak
  def run
    [1].tap { break 7 }
  end
end
TapBreak.new.run
