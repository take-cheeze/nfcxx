%% The real lists module of OTP lowered: its results equal the interpreter's, and the compiler, io:format and the rest of the
%% system then run on the lowered code. (lists's BIF stubs, reverse/2 and the like, are left to the loader's BIFs.)
-module(lists_check).
-export([main/0]).
calls() ->
    L = lists:seq(1, 50), R = [{I, I * 2, x} || I <- L], S = [5, 3, 9, 1, 7, 3, 1],
    [{seq, [1, 100]}, {seq, [10, 1, -3]}, {reverse, [L]}, {reverse, [L, [a]]}, {append, [L, S]}, {append, [[L, S, L]]},
     {member, [7, L]}, {member, [77, L]}, {nth, [10, L]}, {nthtail, [10, L]}, {last, [L]}, {sum, [L]}, {max, [S]}, {min, [S]},
     {keyfind, [7, 1, R]}, {keyfind, [777, 1, R]}, {keymember, [7, 1, R]}, {keydelete, [7, 1, R]}, {keystore, [7, 1, R, {7, z, z}]},
     {keyreplace, [7, 1, R, {7, z, z}]}, {sort, [S]}, {usort, [S]}, {merge, [[1, 3, 5], [2, 4, 6]]}, {zip, [L, L]}, {unzip, [[{1, a}, {2, b}]]},
     {flatten, [[[1, [2, [3]]], 4, [[5]]]]}, {delete, [3, S]}, {duplicate, [5, x]}, {sublist, [L, 5]}, {sublist, [L, 5, 3]}, {split, [5, L]},
     {prefix, [[1, 2], L]}, {suffix, [[49, 50], L]}, {concat, [[a, 1, "x"]]}, {subtract, [L, S]}, {delete, [99, S]}, {sort, [[b, a, c, 1, 2.5]]},
     {reverse, [lists:seq(1, 100000)]}, {sum, [lists:seq(1, 100000)]}, {nth, [0, L]}, {last, [[]]}, {max, [[]]}, {sum, [[a]]}, {flatten, [a]},
     {foldl, [fun(X, A) -> X + A end, 0, L]}, {map, [fun(X) -> X * 2 end, L]}, {filter, [fun(X) -> X rem 2 =:= 0 end, L]},
     {all, [fun(X) -> X > 0 end, L]}, {any, [fun(X) -> X > 49 end, L]}, {seq, [3, 1]}, {sort, [fun(A, B) -> A >= B end, S]}, {mapfoldl, [fun(X, A) -> {X, A + X} end, 0, L]}].
run(Calls) -> [one(F, A) || {F, A} <- Calls].
one(F, A) -> try {ok, apply(lists, F, A)} catch C:R -> {C, R} end.
main() ->
    Calls = calls(),
    Before = run(Calls),
    {Attached, Skipped} = erts_debug:beambc_attach(lists),
    After = run(Calls),
    Bad = [{C, B, A} || {C, B, A} <- lists:zip3(Calls, Before, After), B =/= A],
    [erlang:display({mismatch, C, B, A}) || {C, B, A} <- lists:sublist(Bad, 6)],
    io:format("lists: attached ~p, skipped ~p, ~p calls, ~p mismatches~n", [Attached, Skipped, length(Calls), length(Bad)]),
    %% the system itself runs on the lowered code from here on: compile a module with it
    {ok, M, _} = compile:forms([{attribute, 1, module, lc_probe}, {attribute, 2, export, [{f, 1}]},
                                {function, 3, f, 1, [{clause, 3, [{var, 3, 'X'}], [], [{op, 3, '+', {var, 3, 'X'}, {integer, 3, 1}}]}]}],
                               [binary, return_errors]),
    io:format("compiled ~p with the lowered lists~n", [M]),
    halt(case Bad of [] -> 0; _ -> 1 end).
