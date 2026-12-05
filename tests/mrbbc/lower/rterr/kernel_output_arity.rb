class OutputSink
  def puts(a, b)
    a + b
  end
  def emit
    puts(1)
  end
end
OutputSink.new.emit
