# nfcast-tjs (TJS2 front-end, M0 skeleton)

Port of the host-CRuby TJS2 seed (`rpg-maker-clone/scripts/tjs2/`) into
nfcxx's self-specializing AST interpreter framework. M0 is a compilable
skeleton only: a `State` type and a `run()` entry point that acknowledges its
source. Real lexer/parser/compiler/VM/object-model work is M1+.

See `rpg-maker-clone/scripts/tjs2/` for the reference implementation and
`docs/notes/nfcast-py.md` for the front-end contract the TJS2 port will follow.
