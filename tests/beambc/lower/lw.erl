-module(lw).
-export([f1/1, f2/2, f3/1, f4/2, f5/1, l1/0, l2/1, l3/0, g1/1, g2/1, g4/1, g5/1, g6/0, g7/2, fib/1, other/1, tail/1, call/1, sum/1, rev/2, mk/1, hd2/1, cmp/2, sel/1, run/0, never/0]).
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
g1(X) when is_list(X) -> hd(X) + length(tl(X)); g1(_) -> none.
g2(T) -> element(2, T).
g4(N) -> N div 3 + N rem 3 + (N band 7) + (N bsl 2) + (-N) + (N bsr 1) + (N bxor 5).
g5(X) -> {is_map(X), is_float(X), is_number(X), is_pid(X)}.
g6() -> self() =:= self().
g7(A, B) -> {A =< B, abs(A - B), max(A, B)}.
l1() -> {a, b, [1, 2, 3], "text", 1.5}.
l2(X) -> case X of "abc" -> str; <<"x">> -> bin; 1.5 -> flt; 100000000000000000000 -> big; {k, v} -> kv; #{a := 1} -> map; _ -> no end.
l3() -> [{x, 1.5}, #{a => 1, b => [2]}, <<1, 2, 3>>, 123456789012345678901234567890].
f1(X) -> fun(Y) -> X + Y end.
f2(F, V) -> F(V) + 1.
f3(L) -> [F(2) || F <- [fun(Y) -> Y * N end || N <- L]].
f4(F, G) -> F(G(1)).
f5(X) -> case is_function(X) of true -> {fun_arity, erlang:fun_info(X, arity)}; false -> no end.
run() -> ok.
