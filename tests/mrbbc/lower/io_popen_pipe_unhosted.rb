def procs
  IO.popen("echo hi", &:read)
rescue NotImplementedError
  :popen_unhosted
end
def pipes
  IO.pipe { |r, w| 1 }
rescue NotImplementedError
  :pipe_unhosted
end
[procs, pipes]
