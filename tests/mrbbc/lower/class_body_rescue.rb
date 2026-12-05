# A rescue in a class body: begin/rescue with the exception, defs and private inside one, two regions in one body.
class Lim
  begin
    raise ArgumentError, "boom"
  rescue ArgumentError => e
    MSG = e.message
  end
  begin
    def ok; :ok; end
    private
    def hidden; :hidden; end
  rescue => e
    MSG2 = e.message
  end
  public
  def call_hidden; hidden; end
  begin
    Integer("x")
  rescue ArgumentError
    BAD = :bad
  end
end
[Lim::MSG, Lim.new.ok, Lim.new.call_hidden, Lim::BAD, (Lim.new.hidden rescue :private)]
