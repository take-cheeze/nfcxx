# The calls of mrbbc_discourse_csp.rb, the same program for CRuby (after the pinned files are required) and for the native
# build (after the same files' source, with their require lines removed). ARGV[0] names the scenario: "default" builds
# ContentSecurityPolicy::Default's directives, "policy" runs a Builder with the extensions given by ext= arguments and
# builds. The other arguments are key=value settings ("~" is nil). The output is the scenario's value and the Rails
# warnings, written by a typed, length-prefixed serializer so no interpreter's inspect format is compared.
def csp_ser(v)
  case v
  when nil then "n"
  when true then "t"
  when false then "f"
  when Symbol then "y" + v.to_s.bytesize.to_s + ":" + v.to_s
  when Integer then "i" + v.to_s
  when String then "s" + v.bytesize.to_s + ":" + v
  when Array then "a" + v.size.to_s + "[" + v.map { |x| csp_ser(x) }.join(",") + "]"
  when Hash then "h" + v.size.to_s + "{" + v.map { |k, x| csp_ser(k) + "=>" + csp_ser(x) }.join(",") + "}"
  else "?" + v.class.to_s
  end
end

# "script-src:'self',/a.js&object-src:x" is {"script-src" => ["'self'", "/a.js"], "object-src" => ["x"]}; a key ending
# in "!" passes its value as one String instead of an Array. A spec without ":" is not a Hash and is passed as is.
def csp_extension(spec)
  return spec unless spec.include?(":")
  ext = {}
  spec.split("&").each do |pair|
    key, sources = pair.split(":", 2)
    if key.end_with?("!")
      ext[key[0, key.size - 1]] = sources
    else
      ext[key] = sources.split(",")
    end
  end
  ext
end

def csp_flag(opts, key)
  opts[key] == "1"
end

scenario = ARGV[0]
opts = {}
exts = []
ARGV[1, ARGV.size - 1].each do |arg|
  key, value = arg.split("=", 2)
  value = nil if value == "~"
  if key == "ext"
    exts << value
  else
    opts[key.to_sym] = value
  end
end

$csp = {
  https: csp_flag(opts, :https),
  frame: csp_flag(opts, :frame),
  embed_any: csp_flag(opts, :embed_any),
  s3: csp_flag(opts, :s3),
  report_uri: opts[:report_uri],
  cdn: opts[:cdn],
  s3_cdn: opts[:s3_cdn],
  s3_asset: opts[:s3_asset],
  base: opts[:base],
  hosts: (opts[:hosts] || "").split(","),
}

report_only = csp_flag(opts, :report_only)
result =
  if scenario == "default"
    ContentSecurityPolicy::Default.new(report_only: report_only).directives
  else
    builder = ContentSecurityPolicy::Builder.new(base_url: opts[:base_url], report_only: report_only)
    exts.each { |spec| builder << csp_extension(spec) }
    builder.build
  end
$stdout.write(csp_ser(result) + "\0" + csp_ser($csp_warnings))
0
