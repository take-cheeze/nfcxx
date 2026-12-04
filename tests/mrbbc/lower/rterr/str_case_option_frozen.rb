# a bang form with an option modifies the receiver: a frozen one is a FrozenError once the options are checked (the
# message is the runtime's, as the pinned mruby words it for downcase! without an option)
"i".freeze.downcase!(:turkic)
