# frozen_string_literal: true

# The static link options of a Path B link, for its two link routes (scripts/nfcxx-pathb.rb's plan, scripts/nfcxx-body.rb).
module PathbStatic
  module_function

  # the whole program is static
  def full?(args)
    args.include?("-static") || args.include?("-static-pie")
  end

  # The -L options that a link with ARGS takes: directories beside LDRT (scripts/pathb-ldrt.rb's output, which writes them)
  # that hold a libgcc_s.a and a libstdc++.a. The links name both libraries, so cc's own -static-libgcc and
  # -static-libstdc++ would leave them shared, and -static would not find the first.
  def dirs(args, ldrt)
    names = []
    names << "static" if full?(args) || args.include?("-static-libgcc")
    names << "static-cxx" if args.include?("-static-libstdc++")
    names.map { |d| "-L#{File.dirname(ldrt)}/#{d}" }
  end
end
