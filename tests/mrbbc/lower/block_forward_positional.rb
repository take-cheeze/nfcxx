# A method's block parameter passed on as a positional argument, returned by the callee and called after both returned.
def capture(&blk)
  consume(blk)
end
def consume(value)
  value
end
capture { 1 }.call
