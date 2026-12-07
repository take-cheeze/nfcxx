# $? is nil before the first child process (and always without the host): a Process::Status query on it is NoMethodError
def last_exit
  $?.exitstatus
end
last_exit
