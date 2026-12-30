# a plugin's model: its schema is the application's, the nearest above it. The table has no id: the call is an ordinary send
class ExtraNote < Base
  def summary = [title, (begin; id; rescue NameError; "no id"; end)]
end
