# Time's errors whose messages hold ": " (an rterr test compares the text after the last one): CRuby's classes and messages
def err
  yield
  :no_error
rescue StandardError => e
  [e.class, e.message]
end
t = Time.utc(2000).freeze  # (a frozen Time's FrozenError is rterr/time_frozen: the runtime has no FrozenError constant to rescue)
a = [err { Time.at(0, 1, :foo) }, err { t.utc }, err { Time.utc(2000, "foo") }, err { Time.at(0).strftime("100%") }, err { Time.at(0).strftime("%5") }]
b = [err { Time.at(0, zone: "UTC") }, err { Time.at(0, in: "+9:00") }, err { Time.at(0, in: "bogus") }, err { Time.new(2000, 1, 1, 0, 0, 0, "+09:61") }, err { Time.at(nil) }, err { Time.at(Time.at(0), 1) }]
c = [err { Time.utc(2000, 1, 1, 0, 0, 0) - "x" }, err { Time.utc(2000, 1, 1, 24, 0, 1) }, err { Time.utc(2000, 0) }, err { Time.utc(2000, 1, 0) }, err { Time.utc(2000, -1) }, err { Time.utc(2000, 1, 1, 0, 60) }, err { Time.at(0).strftime(1) }]
[a, b, c]
