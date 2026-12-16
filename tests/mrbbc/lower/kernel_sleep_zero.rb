# Kernel#sleep with 0 or 1 arguments
def wait_forever
  sleep
end

[sleep(0).class, sleep(0.001) >= 0]
