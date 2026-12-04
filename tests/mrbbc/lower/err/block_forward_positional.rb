def capture(&blk)
  consume(blk)
end
def consume(value)
  value
end
capture { 1 }
