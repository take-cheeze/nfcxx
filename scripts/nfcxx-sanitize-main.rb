# Native entry adapter for the unchanged check function in nfcxx-sanitize.rb.
def nfcxx_sanitize_run(args)
  unless args[0] == "check" && args[2]
    $stderr.write("nfcxx-sanitize: check SANITIZE FREESTANDING\n")
    return 1
  end
  message = check(args[1], args[2])
  if message
    $stderr.write(message + "\n")
    return 2
  end
  0
end
