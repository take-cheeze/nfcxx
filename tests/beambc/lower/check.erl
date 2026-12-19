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
     {m1, [5]}, {m2, [#{}]}, {m2, [#{a => 1, q => 2}]}, {m3, [#{x => 1}, k]}, {m3, [#{}, 1]}, {m3, [#{k => old}, k]},
     {m4, [#{a => 1, b => 2}]}, {m4, [#{c => 3}]}, {m4, [#{}]}, {m4, [x]}, {m5, [#{a => 1}]}, {m5, [#{}]}, {m5, [x]},
     {r1, [{r, 1, 2, 3, 4}]}, {r1, [{r, 1, 2, 3, 4}]}, {m2, [maps:from_list([{I, I} || I <- lists:seq(1, 100)])]},
     {m3, [maps:from_list([{I, I} || I <- lists:seq(1, 100)]), 50]},
     {n1, [[]]}, {n1, [lists:seq(1, 10)]}, {n1, [lists:seq(1, 300000)]}, {n2, [5]}, {n2, [-(1 bsl 80)]}, {n2, [1.5]},
     {t5, [fun() -> error(z) end]}, {g1, [[1, 2, 3]]}, {l2, [100000000000000000000]},
     {m6, [#{a => 1}, a, fun(X) -> X + 5 end]}, {m7, [#{a => 1}, b, fun(X) -> {X} end]}, {m6, [#{a => 1, b => 2, c => 3}, b, fun(X) -> X * 7 end]},
     {pf, [[1, 2, 3], #{1 => 9, 2 => 1, 3 => 1}, []]}, {pf, [[1, 2, 3], #{1 => 1, 2 => 1, 3 => 1}, [a, b, c, d, e]]},
     {pf, [[1, 2, 3, 4, 5], #{1 => 1, 2 => 1, 3 => 9, 4 => 1, 5 => 1}, []]}, {pf, [[1, 2], #{1 => 1, 2 => 1}, []]},
     {u0, [fun() -> ok end]}, {u0, [fun() -> error(x) end]}, {u1, [fun() -> error(boom) end]}, {u1, [fun() -> 3 end]}, {u2, [fun() -> throw(t) end]}, {u2, [fun() -> error(e) end]},
     {q1, [fun(X) -> X end, 1]}, {q1, [fun(X) -> X end, 2]}, {q1, [fun() -> ok end, 0]}, {q1, [a, 1]}, {q1, [fun(_, _) -> ok end, 2]},
     {bs1, [<<1, 2, 3, 4>>]}, {bs1, [<<1>>]}, {bs1, [x]}, {bs1, [<<1, 2, 3:3>>]}, {bs2, [<<"GET /a">>]}, {bs2, [<<"PUT x">>]}, {bs2, [<<"POST">>]},
     {bs3, [<<1, 2, 255, 255, 255, 254, 7, 9, 9>>]}, {bs3, [<<1, 2>>]}, {bs4, [<<1, 2, 3, 4, 5>>]}, {bs4, [binary:copy(<<7>>, 100000)]}, {bs4, [<<1, 2, 3:4>>]},
     {bs5, [<<"héllo wörld ", 8364/utf8, 128512/utf8>>]}, {bs5, [<<255>>]}, {bs6, [<<3, "abcdef">>]}, {bs6, [<<9, "ab">>]}, {bs6, [<<>>]},
     {bs7, [<<1:64, 5:100, 9>>]}, {bs7, [<<200, 1, 2>>]}, {bs7, [<<>>]}, {bs7, [<<0:3>>]},
     {bc1, [1, <<"yz">>]}, {bc1, [300, <<>>]}, {bc1, [a, <<"y">>]}, {bc1, [1, y]}, {bc1, [1, <<1:3>>]}, {bc2, [<<"abc">>]}, {bc2, [<<1:3>>]}, {bc2, [x]},
     {bc3, [65, 8, <<"abcdefgh">>]}, {bc3, [65, 8, <<"abc">>]}, {bc3, [-1, 4, <<"abcd">>]}, {bc3, [1, -2, <<>>]}, {bc3, [1, a, <<>>]}, {bc3, [1, 1 bsl 80, <<>>]}, {bc3, [1 bsl 70, 70, <<0:560>>]}, {bc3, [x, 8, <<"abcdefgh">>]},
     {bc4, [[1, 2, 3], <<>>]}, {bc4, [lists:seq(1, 5000), <<"p">>]}, {bc4, [[a], <<>>]}, {bc5, [<<1, 2, 3>>, 0]}, {bc5, [binary:copy(<<7>>, 100000), 0]},
     {bc6, [0]}, {bc6, [5]}, {bc6, [100]}, {bc6, [100000]}, {bc7, [<<"abcdefgh">>, <<1:5>>]}, {bc8, [1.5, <<"abcd">>]}, {bc8, [1, <<"a">>]}, {bc8, [a, <<"abcd">>]},
     {bc9, [[1, 2, 3, 200]]}, {bc9, [lists:seq(1, 20000)]}, {bc9, [[a]]},
     {ap1, [lists, reverse, [1, 2, 3]]}, {ap1, [erlang, length, [1, 2]]}, {ap1, [erlang, error, boom]}, {ap1, [erlang, throw, t]}, {ap1, [nomod, f, 1]}, {ap1, [lists, nofun, 1]},
     {ap1, [lists, reverse, x]}, {ap1, [1, f, 2]}, {ap1, [lists, 1, 2]}, {ap2, [lists, append, [1]]}, {ap2, [lists, nope, [1]]}, {ap3, [reverse, [[1, 2, 3]]]}, {ap3, [seq, [1, 5]]}, {ap3, [seq, [1]]}, {ap3, [seq, a]},
     {sd1, [self(), hi]}, {sd1, [nonexistent_registered_name_x, hi]}, {sd1, [1, hi]}, {sd1, [{a, b}, hi]}, {sd1, [spawn(fun() -> ok end), hi]}, {sd2, [10]}, {sd2, [10000]},
     {sv1, [a]}, {sv1, [k]}, {sv1, [e]}, {sv1, [zz]}, {sv1, [1]}, {sv1, ["a"]}, {sv2, [1]}, {sv2, [7]}, {sv2, [-4]}, {sv2, [1000000000000]}, {sv2, [5]}, {sv2, [a]}, {sv2, [1.0]},
     {sv3, [{}]}, {sv3, [{1, 2, 3}]}, {sv3, [{1, 2, 3, 4}]}, {sv3, [{1, 2, 3, 4, 5}]}, {sv3, [x]},
     {mg1, [#{a => 1}, a]}, {mg1, [#{a => 1}, b]}, {mg1, [#{}, 1]}, {mg1, [x, a]}, {mg1, [maps:from_list([{I, I} || I <- lists:seq(1, 100)]), 77]}, {mg1, [maps:from_list([{I, I} || I <- lists:seq(1, 100)]), 777]},
     {mg2, [#{a => 1}, 0]}, {mg2, [#{b => 1}, 0]}, {mg2, [maps:from_list([{I, I} || I <- lists:seq(1, 100)] ++ [{a, 5}]), 0]}, {mg2, [x, 0]},
     %% errors: the class and the reason must match
     {sum, [[1, a]]}, {sum, [[1 | 2]]}, {fib, [a]}, {hd2, [x]}, {cmp, [a, 1]}, {other, [foo]}, {g2, [{a}]}, {g2, [x]}, {g4, [a]}, {g1, [[a]]}, {n1, [[a | b]]}, {n1, [x]}, {f2, [notfun, 1]}, {f2, [fun(A, B) -> A + B end, 1]}].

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
