pattern = "html".freeze
matched = "text/html".freeze[pattern]
result = ["text/html"["text/html"], "text"["missing"], "abc"[""], ""[""], ""["x"], "aaa"["aa"], "a\0b"["\0b"], "日本語"["本"], matched, matched.equal?(pattern), matched.frozen?, "text/html".__send__(:[], "html")]
result
