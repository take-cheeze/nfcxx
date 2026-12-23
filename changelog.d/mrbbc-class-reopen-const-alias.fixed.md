mrbbc: `class X` (and `module X`) reopens the class the constant `X` names when that class has another name
(`Bitmap = RGSS::Bitmap`, then `class Bitmap`), instead of making a new, empty class `X`: an `alias` of one of its
methods in that body was a NameError, and methods defined there went to the wrong class. The body's constants and class
variables are that class's too (a constant set in such a body was uninitialized when the body or its methods read it).
