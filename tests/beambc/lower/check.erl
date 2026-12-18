%% Calls the functions of lw before and after erts_debug:beambc_attach(lw) and compares the results: values, errors and
%% the reason of each error (the stack traces differ in details that tests/beambc/lower/README names). Prints one line
%% per check; exit status 0 only if everything matched.
-module(check).
-export([main/0]).

calls() ->
    [{fib, [20]}, {fib, [0]}, {other, [5]}, {tail, [7]}, {call, [9]},
     {sum, [lists:seq(1, 100)]}, {sum, [[]]}, {sum, [lists:seq(1, 100000)]},
     {rev, [lists:seq(1, 50), []]}, {rev, [lists:seq(1, 100000), []]},
     {mk, [41]}, {hd2, [{1, 2, [3, 4]}]}, {cmp, [3, 2]}, {cmp, [1, 2]}, {cmp, [2, 2]},
     {sel, [a]}, {sel, [c]}, {sel, [77]}, {sel, [zz]}, {sel, [1.5]},
     {other, [1 bsl 58]}, {call, [1 bsl 59]}, {other, [-(1 bsl 59)]},
     {g1, [[5, 6, 7]]}, {g1, [x]}, {g2, [{a, b, c}]}, {g4, [1000]}, {g4, [-17]}, {g4, [1 bsl 62]}, {g4, [123456789012345678901234567890]},
     {g5, [#{}]}, {g5, [1.5]}, {g5, [3]}, {g5, [self()]}, {g5, [a]}, {g6, []}, {g7, [1, 2]}, {g7, [3.5, 2]},
     {l1, []}, {l2, ["abc"]}, {l2, [<<"x">>]}, {l2, [1.5]}, {l2, [100000000000000000000]}, {l2, [{k, v}]}, {l2, [#{a => 1}]}, {l2, [zz]}, {l3, []},
     {f2, [fun(A) -> A * 3 end, 5]}, {f2, [lw:f1(10), 5]}, {f3, [[1, 2, 3]]}, {f4, [fun(A) -> A + 1 end, fun(A) -> A * 10 end]},
     {f5, [fun(A) -> A end]}, {f5, [3]},
     {t1, [fun() -> 1 end]}, {t1, [fun() -> error(boom) end]}, {t1, [fun() -> throw(up) end]}, {t1, [fun() -> exit(down) end]},
     {t2, [fun() -> erlang:error(badarg) end]}, {t2, [fun() -> throw(x) end]}, {t2, [fun() -> exit(y) end]}, {t2, [fun() -> ok end]},
     {t2, [fun() -> error(other) end]}, {t3, [fun() -> 7 end]}, {t3, [fun() -> throw(thrown) end]}, {t3, [fun() -> error(e) end]},
     {t3, [fun() -> exit(x) end]}, {t4, [1]}, {t4, [a]}, {t5, [fun() -> error(z) end]}, {t5, [fun() -> hd([]) end]},
     {b1, [<<1, 2>>]}, {b1, [<<1:3>>]}, {b1, [make_ref()]}, {b1, [hd(erlang:ports() ++ [none])]}, {b1, [a]},
     %% errors: the class and the reason must match
     {sum, [[1, a]]}, {sum, [[1 | 2]]}, {fib, [a]}, {hd2, [x]}, {cmp, [a, 1]}, {other, [foo]}, {g2, [{a}]}, {g2, [x]}, {g4, [a]}, {g1, [[a]]}, {f2, [notfun, 1]}, {f2, [fun(A, B) -> A + B end, 1]}].

run(Calls) -> [norm(one(F, A)) || {F, A} <- Calls].

%% the line of the caller (check) in a stack trace differs between the two runs: the calls are at different places
norm({check, F, A, L}) when is_list(L) -> {check, F, A};
norm(T) when is_tuple(T) -> list_to_tuple([norm(E) || E <- tuple_to_list(T)]);
norm([H | T]) -> [norm(H) | norm(T)];
norm(X) -> X.
one(F, A) -> try {ok, apply(lw, F, A)} catch C:R -> {C, R} end.

main() ->
    {module, lw} = code:ensure_loaded(lw),
    Calls = calls(),
    Before = run(Calls),
    {Attached, Skipped} = erts_debug:beambc_attach(lw),
    After = run(Calls),
    Bad = [{C, B, A} || {C, B, A} <- lists:zip3(Calls, Before, After), B =/= A],
    [io:format("MISMATCH ~p: interpreted ~p, lowered ~p~n", [C, B, A]) || {C, B, A} <- Bad],
    %% literals must survive collections: keep them live across forced garbage collections, fullsweep too
    Lits = [lw:l3() || _ <- lists:seq(1, 200)],
    [begin erlang:garbage_collect(), _ = lists:seq(1, 2000) end || _ <- lists:seq(1, 20)],
    erlang:garbage_collect(self(), [{type, major}]),
    LitsOk = lists:all(fun(L) -> L =:= hd(Lits) end, Lits) andalso hd(Lits) =:= lw:l3(),
    LitsOk orelse io:format("MISMATCH: literals changed across garbage collections~n"),
    io:format("attached ~p, skipped ~p, ~p calls, ~p mismatches~n", [Attached, Skipped, length(Calls), length(Bad)]),
    halt(case {Bad, Attached > 0, LitsOk} of {[], true, true} -> 0; _ -> 1 end).
