# Preloaded into pathb-ssa-build by scripts/pathb-fpatch.rb: writes the functions its exception tables' analysis found to
# let no exception out (Qbe.nothrow, scripts/pathb-ssa-qbe.rb) to NFCXX_FPATCH_NOTHROW.
at_exit do
  File.write(ENV.fetch("NFCXX_FPATCH_NOTHROW"), Qbe.nothrow.keys.map { |k| "#{k.gsub("$", "_x24_")}\n" }.join) if defined?(Qbe.nothrow) && Qbe.nothrow
end
