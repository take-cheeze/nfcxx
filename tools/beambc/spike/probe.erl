-module(probe).
-export([run/0, fib/1, boom/1, tail/1, call/1, callgc/1, callerr/1, other/1, churn/1, crash/1, never/0]).

never() -> erlang:load_nif("x", 0).          %% makes the loader pad every function (may_load_nif)

fib(N) when N < 2 -> N;
fib(N) -> fib(N-1) + fib(N-2).
boom(X) -> error({boom, X}).
other(X) -> X + 1000.
tail(X) -> other(X).
call(X) ->
    Y = other(X),
    Z = Y + X,
    case Z of
        _ when is_integer(Z) -> Z;
        _ -> erlang:error({unexpected, Z, X, Y, a, b, c, d, e})
    end.
churn(L) ->
    lists:foreach(fun(_) -> erlang:garbage_collect(), lists:seq(1, 5000) end, lists:seq(1, 50)),
    L.
callgc(L) ->
    R = churn(L),
    Len = length(R),
    case Len of
        _ when Len >= 0 -> Len;
        _ -> erlang:error({unexpected, Len, L, R, a, b, c, d, e, f})
    end.
crash(X) -> erlang:error({crash, X}).
callerr(X) ->
    R = crash(X),
    case R of
        _ when R =:= X -> R;
        _ -> erlang:error({unexpected, R, X, a, b, c, d, e, f, g, h})
    end.

red() -> {reductions, N} = erlang:process_info(self(), reductions), N.

run() ->
    L = lists:seq(1, 300),
    Ref = {fib(22), tail(5), call(7), callgc(L)},
    R0 = red(), _ = fib(22), R1 = red(),
    [erts_debug:beambc_patch(probe, F, A) || {F, A} <- [{fib,1},{boom,1},{tail,1},{call,1},{callgc,1},{callerr,1}]],
    R2 = red(), N = fib(22), R3 = red(),
    erlang:display({patched, [erts_debug:beambc_patch(probe, F, A) || {F, A} <- [{fib,1}]]}),
    erlang:display({reductions_emulated_fib22, R1 - R0, reductions_native_fib22, R3 - R2}),
    erlang:display({expected, Ref}),
    erlang:display({got, {N, tail(5), call(7), callgc(L)}}),
    erlang:display({boom, catch_st(fun() -> boom(1) end)}),
    erlang:display({callerr, catch_st(fun() -> callerr(1) end)}),
    ok.

catch_st(F) -> try F() of V -> {value, V} catch C:R:S -> {C, R, [{M,Fn,A} || {M,Fn,A,_} <- S]} end.
