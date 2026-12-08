# Calls BrowserDetection and ContentBuffer (after the pinned whole files are loaded) and writes a length-prefixed result.
op = ARGV.fetch(0)
out =
  case op
  when 'detect'
    ua = ARGV[1] == '__NIL__' ? nil : ARGV.fetch(1)
    [BrowserDetection.browser(ua), BrowserDetection.device(ua), BrowserDetection.os(ua)]
  when 'buffer_ops'
    initial = ARGV.fetch(1)
    buf = ContentBuffer.new(initial)
    ARGV.drop(2).each do |spec|
      kind, rest = spec.split(':', 2)
      case kind
      when 'del'
        sr, sc, fr, fc = rest.split(/[:,]/).map(&:to_i)
        buf.apply_transform!(operation: :delete, start: { row: sr, col: sc }, finish: { row: fr, col: fc })
      when 'ins'
        coords, text = rest.split(':', 2)
        sr, sc = coords.split(',').map(&:to_i)
        buf.apply_transform!(operation: :insert, start: { row: sr, col: sc }, text: text)
      else
        raise "unknown transform #{kind}"
      end
    end
    buf.to_s
  else
    raise "unknown op #{op}"
  end

def encode_value(v)
  case v
  when Symbol then "Y:#{v}"
  when String then "S#{v.bytesize}:#{v}"
  when Array then "A#{v.size}:[#{v.map { |x| encode_value(x) }.join(',')}]"
  else raise "unexpected #{v.class}"
  end
end

$stdout.write("#{encode_value(out)}\n")
