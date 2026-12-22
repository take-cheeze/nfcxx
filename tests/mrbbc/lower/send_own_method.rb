# A program method named send, called with nothing (Email::Sender#send): the receiver's own runs, explicit and self calls, and a
# receiver without one raises as CRuby's builtin send does. The .want is CRuby's.
class Sender
  def initialize(x) = @x = x
  def send = "sent #{@x}"
  def again = send
end
class Quiet
  private def send = "private"
  def inside = send
end
class Other
end
def err
  yield
rescue ArgumentError, NoMethodError => e
  [e.class.to_s, e.message[0, 20]]
end
result = [Sender.new(1).send, Sender.new(2).again, Quiet.new.inside, err { Quiet.new.send }, err { Other.new.send }, err { 1.send }]
result
