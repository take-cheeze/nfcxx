mrbbc: `class X` (and `module X`) reopens the class the constant `X` names when that class has another name
(`Bitmap = RGSS::Bitmap`, then `class Bitmap`), instead of making a new, empty class `X`: an `alias` of one of its
methods in that body was a NameError, and methods defined there went to the wrong class.
