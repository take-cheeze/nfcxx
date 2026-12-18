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
     %% errors: the class and the reason must match
     {sum, [[1, a]]}, {sum, [[1 | 2]]}, {fib, [a]}, {hd2, [x]}, {cmp, [a, 1]}, {other, [foo]}].

run(Calls) -> [one(F, A) || {F, A} <- Calls].
one(F, A) -> try {ok, apply(lw, F, A)} catch C:R -> {C, R} end.

main() ->
    {module, lw} = code:ensure_loaded(lw),
    Calls = calls(),
    Before = run(Calls),
    {Attached, Skipped} = erts_debug:beambc_attach(lw),
    After = run(Calls),
    Bad = [{C, B, A} || {C, B, A} <- lists:zip3(Calls, Before, After), B =/= A],
    [io:format("MISMATCH ~p: interpreted ~p, lowered ~p~n", [C, B, A]) || {C, B, A} <- Bad],
    io:format("attached ~p, skipped ~p, ~p calls, ~p mismatches~n", [Attached, Skipped, length(Calls), length(Bad)]),
    halt(case {Bad, Attached > 0} of {[], true} -> 0; _ -> 1 end).
