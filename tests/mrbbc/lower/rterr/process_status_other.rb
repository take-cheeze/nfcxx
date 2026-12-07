# success? lowers as Process::Status#success? on any receiver (the runtime's mrbbc_process_send): another receiver is
# NoMethodError
def ok?(status)
  status.success?
end
ok?(3)
