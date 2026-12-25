# SignalException and Interrupt, which rescue without a class does not catch
class Shutdown < Interrupt; end
def try
  yield
rescue => e
  p [:standard, e.class]
rescue Interrupt => e
  p [:interrupt, e.class, e.message, e.signo, e.signm]
rescue SignalException => e
  p [:signal, e.class, e.message, e.signo]
end
try { raise Interrupt }
try { raise Shutdown, "stop" }
try { raise SignalException, "TERM" }
try { raise SignalException, "SIGHUP" }
try { raise SignalException.new(15) }
try { raise SignalException.new(:INT) }
try { raise SignalException, "NOPE" }
p Shutdown.ancestors.take(4), Interrupt.superclass.superclass
