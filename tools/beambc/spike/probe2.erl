-module(probe2).
-export([run/0, spin/1, never/0]).
never() -> erlang:load_nif("x", 0).
spin(N) ->
    case N of
        _ when N >= 0 -> done;
        _ -> erlang:error({bad, N, a, b, c, d, e, f, g})
    end.
count(Ref, C) ->
    receive {'DOWN', Ref, _, _, R} -> {R, C}
    after 0 -> erlang:yield(), count(Ref, C + 1)
    end.
run() ->
    ok = erts_debug:beambc_patch(probe2, spin, 1),
    {_Pid, Ref} = spawn_opt(fun() -> ok = spin(3000000) end, [monitor]),
    erlang:display({yield_test_down_and_main_slices, count(Ref, 0)}),
    Mods = [lists, maps, erl_scan, io_lib_format, gen_server, string, unicode, binary, proplists, sets],
    [code:ensure_loaded(M) || M <- Mods],
    All = lists:append([[W || {_,_,W} <- erts_debug:beambc_sizes(M)] || M <- Mods]),
    T = length(All),
    erlang:display({functions, T,
        lt2, length([W || W <- All, W < 2]),
        lt5, length([W || W <- All, W < 5]),
        lt9, length([W || W <- All, W < 9])}).
