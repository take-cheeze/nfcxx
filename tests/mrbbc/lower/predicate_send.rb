name = :nil?
other = "empty?"
[nil.__send__(name), [].__send__(other), "a".__send__(:to_sym), "b".__send__(:intern)]
