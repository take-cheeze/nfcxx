class ZipReceiver
  def zip(value)
    [:ruby, value]
  end
end

rows = []
result = [1, 2].zip([:a]) { |row| rows << row }
[ZipReceiver.new.zip(:defined), [1, 2].zip([:a]), rows, result]
