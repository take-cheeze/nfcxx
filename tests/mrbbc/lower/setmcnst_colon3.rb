module Outer
  ::Published = self
  Inner = 1
end
Outer::Later = 2
[Published.equal?(Outer), Outer::Inner, Outer::Later]
