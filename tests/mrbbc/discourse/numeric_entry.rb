# The calls of mrbbc_discourse_numeric.rb, the same program for CRuby (after the pinned files are required) and for the
# native build (after the same files' source). ARGV[0] names the call; the other arguments are its inputs. The result is
# written by a typed, length-prefixed serializer, so nil, false, an empty String, an Integer and a Float stay distinct and
# no interpreter's inspect format is compared.
def numeric_ser(v)
  case v
  when nil then "n"
  when true then "t"
  when false then "f"
  when Integer then "i" + v.to_s
  when Float then "d" + v.to_s
  when String then "s" + v.bytesize.to_s + ":" + v
  when Array then "a" + v.size.to_s + "[" + v.map { |x| numeric_ser(x) }.join(",") + "]"
  when Hash then "h" + v.size.to_s + "{" + v.map { |k, x| numeric_ser(k) + "=>" + numeric_ser(x) }.join(",") + "}"
  else "?" + v.class.to_s
  end
end

# "1,2,3" is [1, 2, 3]; "" is []; "~" is nil
def numeric_ints(text)
  return nil if text == "~"
  text.split(",").map { |x| x.to_i }
end

def numeric_call(name, args)
  case name
  when "brightness" then ColorMath.brightness(args[0])
  when "luminance" then ColorMath.relative_luminance(args[0])
  when "contrast" then ColorMath.contrast_ratio(args[0], args[1])
  when "scale" then ColorMath.scale_color_lightness(args[0], args[1].to_f)
  when "diff" then ColorMath.dark_light_diff(args[0], args[1], args[2].to_f, args[3].to_f)
  when "hex_to_rgb" then ColorMath::Converters.hex_to_rgb(args[0])
  when "rgb_to_hex" then ColorMath::Converters.rgb_to_hex(numeric_ints(args[0]))
  when "rgb_to_hsl" then ColorMath::Converters.rgb_to_hsl(args[0].to_i, args[1].to_i, args[2].to_i)
  when "hsl_to_rgb" then ColorMath::Converters.hsl_to_rgb(args[0].to_i, args[1].to_i, args[2].to_i)
  when "hsl_to_rgb_f" then ColorMath::Converters.hsl_to_rgb(args[0].to_f, args[1].to_f, args[2].to_f)
  when "hue" then ColorMath::Converters.hue_to_rgb(args[0].to_f, args[1].to_f, args[2].to_f)
  when "encode" then Base62.encode(args[0].to_i)
  when "encode_pow" then Base62.encode(args[0].to_i**args[1].to_i)
  when "decode" then Base62.decode(args[0])
  when "round_trip" then Base62.decode(Base62.encode(args[0].to_i))
  when "keys" then [Base62::KEYS_HASH.size, Base62::KEYS_HASH["0"], Base62::KEYS_HASH["z"], Base62::KEYS_HASH["Z"], Base62::BASE]
  when "gaps"
    gaps = Gaps.new(numeric_ints(args[0]), numeric_ints(args[1]))
    [gaps.before, gaps.after, gaps.empty?]
  else "unknown call"
  end
end

def numeric_run(name, args)
  numeric_ser(numeric_call(name, args))
rescue RuntimeError => e
  "E" + e.class.to_s + ":" + e.message
end

$stdout.write(numeric_run(ARGV[0], ARGV[1, ARGV.size - 1]))
0
