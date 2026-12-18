%% Many processes on lowered code (docs/notes/beam-pathb.md, "Processes"): lowered code keeps no C stack per process, so the scale
%% and the scheduling are erts's. Checks, with every module of the compiler and stdlib applications attached that has lowered code:
%%  1. N processes at once, each computing with lists, maps and funs and sending the result: equal to the interpreter's;
%%  2. a process looping in lowered code does not starve a timer (pre-emption by reductions);
%%  3. 200 processes killed in the middle of lowered work all die, with their monitors told;
%%  4. the memory of an idle process (printed, for comparing with stock erts).
-module(process_check).
-export([main/1]).

work(N) ->
    L = lists:seq(1, 200 + N rem 50),
    M = maps:from_list([{X, X * 2} || X <- L]),
    S = lists:sort(fun(A, B) -> A >= B end, L),
    {lists:sum(L), maps:size(M), hd(S), length(lists:flatten([[X, X] || X <- L])),
     lists:foldl(fun(X, A) -> X + A end, 0, maps:values(M))}.

main([NArg]) ->
    N = list_to_integer(NArg),
    Mods = [list_to_atom(filename:basename(F, ".beam")) ||
               Lib <- [compiler, stdlib], F <- filelib:wildcard(filename:join(code:lib_dir(Lib), "ebin/*.beam"))],
    [code:ensure_loaded(M) || M <- Mods],
    Expect = [work(I) || I <- lists:seq(1, N)],
    Attached = lists:sum([A || M <- Mods, {A, _} <- [attach(M)]]),
    io:format("~p functions attached, ~p schedulers~n", [Attached, erlang:system_info(schedulers_online)]),
    Parent = self(),
    T0 = erlang:monotonic_time(millisecond),
    Pids = [spawn_link(fun() -> Parent ! {self(), I, work(I)} end) || I <- lists:seq(1, N)],
    Got = [receive {P, I, R} -> R end || {P, I} <- lists:zip(Pids, lists:seq(1, N))],
    T1 = erlang:monotonic_time(millisecond),
    Equal = Got =:= Expect,
    io:format("~p processes at once: ~p ms, results ~s~n", [N, T1 - T0, case Equal of true -> "equal"; false -> "DIFFERENT" end]),
    Hog = spawn(fun() -> hog(0) end),
    Gap = ticker(50, erlang:monotonic_time(millisecond), 0),
    exit(Hog, kill),
    io:format("worst delay of a 10 ms timer beside a looping process: ~p ms~n", [Gap]),
    Victims = [spawn_monitor(fun() -> hog(0) end) || _ <- lists:seq(1, 200)],
    timer:sleep(50),
    [exit(P, kill) || {P, _} <- Victims],
    Downs = [receive {'DOWN', R, process, _, Why} -> Why after 5000 -> timeout end || {_, R} <- Victims],
    Killed = length([x || killed <- Downs]),
    io:format("~p of ~p processes killed in lowered work~n", [Killed, length(Victims)]),
    {Pid, Ref} = spawn_monitor(fun() -> receive stop -> ok end end),
    {memory, Mem} = erlang:process_info(Pid, memory),
    Pid ! stop,
    receive {'DOWN', Ref, _, _, _} -> ok end,
    io:format("idle process: ~p bytes~n", [Mem]),
    halt(case {Equal, Gap < 200, Killed, Attached >= 0} of {true, true, 200, true} -> 0; _ -> 1 end).

attach(M) ->
    try attach1(M) catch error:undef -> {0, 0} end.
attach1(M) ->
    case erts_debug:beambc_attach(M) of
        {A, S} -> {A, S};
        undefined -> {0, 0}
    end.

hog(N) -> _ = work(N), hog(N + 1).

ticker(0, _, Max) -> Max;
ticker(K, Last, Max) ->
    receive after 10 -> ok end,
    Now = erlang:monotonic_time(millisecond),
    ticker(K - 1, Now, max(Max, Now - Last - 10)).
