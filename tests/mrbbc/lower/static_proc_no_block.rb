class OwnProc
  def proc
    "own"
  end

  def call_it
    proc
  end
end

r = []
r << OwnProc.new.call_it
begin
  proc
rescue ArgumentError
  r << "no_blk_ok"
end
begin
  [1].map { proc }
rescue ArgumentError
  r << "no_blk_in_block_ok"
end
r
