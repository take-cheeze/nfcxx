class IterationSource
  def each
    yield :item
  end
end

def dispatch(receiver, name, args, options, &block)
  receiver.__send__(name, *args, **options, &block)
end

dispatch(IterationSource.new, :each, [], {}) { |value| value }
