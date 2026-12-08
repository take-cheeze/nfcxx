s1 = "hello".b.encode("UTF-8", "US-ASCII")
s2 = "a\xFFb".b.encode("UTF-8", "UTF-8", invalid: :replace)
s3 = +"hello".b
s3.encode!("UTF-8", "US-ASCII")
s4 = "plain".encode
s5 = "a\xFFb".b.encode("US-ASCII", "UTF-8", invalid: :replace)
[s1, s1.encoding.name, s2.bytes, s2.encoding.name, s3, s3.encoding.name, s4, s4.encoding.name, s5, s5.encoding.name]
