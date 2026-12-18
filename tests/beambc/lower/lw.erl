-module(lw).
-export([fib/1, other/1, tail/1, call/1, sum/1, rev/2, mk/1, hd2/1, cmp/2, sel/1, run/0, never/0]).
never() -> erlang:load_nif("x", 0).    %% the loader pads functions of a module that may load a NIF
fib(N) when N < 2 -> N;
fib(N) -> fib(N-1) + fib(N-2).
other(X) -> X + 1000.
tail(X) -> other(X).
call(X) -> Y = other(X), Y * 2 + X.
sum([]) -> 0;
sum([H|T]) -> H + sum(T).
rev([], Acc) -> Acc;
rev([H|T], Acc) -> rev(T, [H|Acc]).
mk(N) -> {N, N + 1, [N, N * 2]}.
hd2({A, B, [C|_]}) -> A + B + C.
cmp(A, B) when A >= B -> ge; cmp(_, _) -> lt.
sel(a) -> 1; sel(b) -> 2; sel(c) -> 3; sel(X) when is_integer(X) -> X; sel(_) -> other.
run() -> ok.
