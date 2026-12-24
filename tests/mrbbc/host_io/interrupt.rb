# Interrupt and SignalException exist for a rescue that names them, outside StandardError.
class Stop < StandardError; end
def try
  yield
rescue Interrupt, SignalException
  :signal
rescue Stop => e
  e.message
end
p try { raise Stop, "stopped" }, try { 1 }
p Interrupt.superclass, SignalException.superclass, Interrupt.ancestors.include?(StandardError)
