%% The OTP compiler and the libraries it uses, lowered, compile OTP's own libraries: the .beam files must equal the interpreter's
%% byte for byte, and the time is reported. Run by tests/beambc/lower/compile.sh in an erts built with the lowered modules.
%%   compile_check:main([OtpSourceRoot])
-module(compile_check).
-export([main/1]).

main([Root]) -> main([Root, "all"]);
main([Root, Limit]) ->
    Dirs = ["lib/stdlib/src", "lib/kernel/src", "lib/compiler/src"],
    Srcs0 = lists:sort(lists:append([filelib:wildcard(filename:join([Root, D, "*.erl"])) || D <- Dirs])),
    Opts = [binary, return_errors, deterministic, nowarn_deprecated_catch, nowarn_deprecated_function,
            nowarn_obsolete_guard, nowarn_unused_vars, nowarn_export_all, nowarn_shadow_vars, nowarn_unused_function,
            {i, filename:join(Root, "lib/stdlib/include")}, {i, filename:join(Root, "lib/kernel/include")},
            {i, filename:join(Root, "lib/compiler/src")}, {i, filename:join(Root, "lib/stdlib/src")},
            {i, filename:join(Root, "lib/kernel/src")}, {i, filename:join(Root, "lib")}],
    Srcs = case Limit of "all" -> Srcs0; _ -> lists:sublist(Srcs0, list_to_integer(Limit)) end,
    Mods = [list_to_atom(filename:basename(F, ".beam")) ||
               Lib <- [compiler, stdlib], F <- filelib:wildcard(filename:join(code:lib_dir(Lib), "ebin/*.beam"))],
    [code:ensure_loaded(M) || M <- Mods],
    io:format("~p sources, interpreted run...~n", [length(Srcs)]),
    {T1, R1} = timed(fun() -> compile_all(Srcs, Opts) end),
    {T1b, R1b} = timed(fun() -> compile_all(Srcs, Opts) end),
    io:format("attaching...~n"),
    Res = [erts_debug:beambc_attach(M) || M <- Mods],
    io:format("attached; lowered run...~n"),
    Attached = lists:sum([A || {A, _} <- Res]),
    Skipped = lists:sum([S || {_, S} <- Res]),
    {T2, R2} = timed(fun() -> compile_all(Srcs, Opts) end),
    {T2b, R2b} = timed(fun() -> compile_all(Srcs, Opts) end),
    Bad = [S || {S, {{A, B}, {C, D}}} <- lists:zip(Srcs, lists:zip(lists:zip(R1, R1b), lists:zip(R2, R2b))),
                not (A =:= B andalso B =:= C andalso C =:= D)],
    Failed = [S || {S, {error, _}} <- lists:zip(Srcs, R1)],
    io:format("~p modules attached (~p functions, ~p left to the interpreter or BIFs)~n", [length(Mods), Attached, Skipped]),
    io:format("~p sources compiled (~p did not compile in either run)~n", [length(Srcs), length(Failed)]),
    io:format("interpreted ~p and ~p ms, lowered ~p and ~p ms~n", [T1, T1b, T2, T2b]),
    [io:format("DIFFERENT: ~s~n", [S]) || S <- lists:sublist(Bad, 10)],
    io:format("~p of ~p results differ~n", [length(Bad), length(Srcs)]),
    halt(case {Bad, Attached > 0} of {[], true} -> 0; _ -> 1 end).

compile_all(Srcs, Opts) ->
    [try compile:file(S, Opts) of
         {ok, _M, Bin} -> {ok, Bin};
         {error, Es, _Ws} -> {error, Es};
         Other -> Other
     catch C:R -> {C, R}
     end || S <- Srcs].

timed(F) ->
    T0 = erlang:monotonic_time(millisecond),
    R = F(),
    {erlang:monotonic_time(millisecond) - T0, R}.
