# Signal.trap, Signal.list, Signal.signame, and Kernel#trap
list = Signal.list
prev1 = trap("USR1") { :handled }
prev2 = Signal.trap(:USR1, "DEFAULT")
prev3 = Signal.trap("USR2", "IGNORE")
prev4 = Signal.trap("USR2", "DEFAULT")

r = [
  list["INT"].is_a?(Integer),
  Signal.signame(list["INT"]),
  prev1,
  prev2.is_a?(Proc),
  prev3,
  prev4,
]
r
