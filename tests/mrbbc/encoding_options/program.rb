# String#encode and encode! with the invalid: and undef: options, and scrub! (the in-place forms), and the ensure_utf8 that
# Discourse's HttpUserAgentEncoder runs on an agent string. The last line raises an Encoding::UndefinedConversionError,
# uncaught, so the exit status is 1.
module HttpUserAgentEncoder
  def self.ensure_utf8(user_agent)
    return "" unless user_agent

    if user_agent.encoding != Encoding::UTF_8
      user_agent = user_agent.encode!("utf-8", invalid: :replace, undef: :replace).scrub!
    end

    user_agent || ""
  end
end

out = []
out << "a\xFFb".force_encoding("UTF-8").encode("UTF-8", invalid: :replace)
out << "a\xE3\x81".force_encoding("UTF-8").encode("UTF-8", invalid: :replace)
out << "aé".encode("US-ASCII", undef: :replace)
out << "aé".encode("BINARY", undef: :replace)
out << "a\xFF\xC3".b.encode("UTF-8", undef: :replace)
out << "a\xFF".b.encode("UTF-8", invalid: :replace, undef: :replace)
out << "a\xFF".force_encoding("US-ASCII").encode("UTF-8", invalid: :replace)
out << "a\xFF".force_encoding("US-ASCII").encode("BINARY", invalid: :replace)
out << "a\xFFb".force_encoding("UTF-8").encode("US-ASCII", invalid: :replace)
out << "a\xFF".b.encode("US-ASCII", undef: :replace)
out << "a\xFFb".force_encoding("UTF-8").encode("UTF-8", invalid: :replace, undef: :replace)
out << "".encode("US-ASCII", undef: :replace)
s = "x\xFFy".dup
s.scrub!
out << s
out << "ok".scrub!
t = "é".dup
t.encode!("US-ASCII", undef: :replace)
out << "#{t} #{t.encoding.name}"
out << "a\xFF".b.encode!("UTF-8", undef: :replace).encoding.name
out << HttpUserAgentEncoder.ensure_utf8("Mozilla\xFF/5.0".b)
out << HttpUserAgentEncoder.ensure_utf8("plain")
out << HttpUserAgentEncoder.ensure_utf8(nil).inspect
$stdout.write(out.join("\n") + "\n")
"é".b.encode("UTF-8")
