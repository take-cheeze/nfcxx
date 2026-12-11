nfcast-rb's World lowers for the interpreter (no per-site caches, no inlined Float, method entry or send-cache code):
method-heavy code runs faster (`bench/objects.rb` 0.24 s to 0.11 s, `fib_loop.rb` 0.105 s to 0.081 s) and an RPG Maker XP
game's scripts load from the IR cache in 0.8 s instead of 1.5 s, with 40% less IR. Float arithmetic is about 7% slower.
