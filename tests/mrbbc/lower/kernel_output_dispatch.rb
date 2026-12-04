class OutputSink
  attr_reader :events
  def initialize
    @events = []
  end
  def puts(*items)
    @events << [:puts, items]
    :put_result
  end
  def print(*items)
    @events << [:print, items]
    :print_result
  end
  private :puts, :print
  def emit
    [puts('inner', 1), print('part')]
  end
end
class InheritedSink < OutputSink
end
class ConsoleOutput
  def emit
    [puts('console'), print('tail'), puts]
  end
end
sink = InheritedSink.new
sink_result = sink.emit
console_result = ConsoleOutput.new.emit
outer_result = [puts('outer'), print('end'), puts]
[sink_result, sink.events, console_result, outer_result]
