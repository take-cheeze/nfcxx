class Temp
  attr_accessor :message_proc
end
$t = Temp.new
class Interp
  def run
    @waiting = true
    $t.message_proc = Proc.new { @waiting = false }
  end
  attr_reader :waiting
end
i = Interp.new
i.run
k = $t.message_proc.class
$t.message_proc.call
[k, i.waiting]
