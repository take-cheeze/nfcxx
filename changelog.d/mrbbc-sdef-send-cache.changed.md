mrbbc: a class method's lookup (`Foo.bar`, `find_sdef_chain`) goes through the method cache, as an instance method's already
did. It walked the singleton method lists of the class, its superclasses and the modules they extend on every call: about
2% of rpg-maker-clone's desktop CPU on a map.
