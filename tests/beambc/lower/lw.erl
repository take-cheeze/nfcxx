-module(lw).
-export([sv1/1, sv2/1, sv3/1, mg1/2, mg2/2, sd1/2, sd2/1, ap1/3, ap2/3, ap3/2, bc1/2, bc2/1, bc3/3, bc4/2, bc5/2, bc6/1, bc7/2, bc8/2, bc9/1, bs1/1, bs2/1, bs3/1, bs4/1, bs5/1, bs6/1, bs7/1, q1/2, u0/1, u1/1, u2/1, pf/3, m6/3, m7/3, n1/1, n2/1, m1/1, m2/1, m3/2, m4/1, m5/1, r1/1, b1/1, t1/1, t2/1, t3/1, t4/1, t5/1, f1/1, f2/2, f3/1, f4/2, f5/1, l1/0, l2/1, l3/0, g1/1, g2/1, g4/1, g5/1, g6/0, g7/2, fib/1, other/1, tail/1, call/1, sum/1, rev/2, mk/1, hd2/1, cmp/2, sel/1, run/0, never/0]).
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
t1(F) -> try F() of V -> {ok, V} catch C:R -> {C, R} end.
t2(F) -> try F() catch error:badarg -> badarg; throw:T -> {thrown, T}; exit:E -> {exit, E} after put(t2_done, true) end.
t3(F) -> catch F().
t4(X) -> try X + 1 catch error:{badarith, _} -> bad; error:badarith -> bad2 end.
t5(F) -> try F() catch C:R:S -> {C, R, length(S) > 0} end.
b1(X) -> {is_binary(X), is_bitstring(X), is_reference(X), is_port(X)}.
m1(K) -> #{a => 1, b => K, c => [K]}.
m2(M) -> M#{a => 10, z => 26}.
m3(M, K) -> M#{K => v}.
m4(#{a := A, b := B}) -> {A, B}; m4(#{c := C}) -> C; m4(_) -> none.
m5(M) -> M#{a := changed}.
-record(r, {a, b, c, d}).
r1(R) -> R#r{b = new, d = 4}.
n1(L) -> length(L) + 1.
n2(X) -> X + 100000000000000000000.
m6(M, K, F) -> M#{K := F(K)}.
m7(M, K, F) -> M#{K => F(K)}.
%% a frame that is trimmed, a try around a recursive call, and a throw that passes through several frames of the same function
pf([L | Ls], Blocks, Tried0) ->
    Blk = maps:get(L, Blocks),
    case Blk > 5 of
        true ->
            {Frames, Tried} = pf_do(L, Blocks, Tried0),
            {F2, T2} = pf(Ls, Blocks, Tried),
            {Frames + F2, T2};
        false ->
            try
                pf(Ls, Blocks, Tried0)
            catch
                throw:{need, For, Tried1} = Reason ->
                    case For > 3 of
                        true ->
                            {Frames, Tried} = pf_do(L, Blocks, Tried1),
                            {F3, T3} = pf(Ls, Blocks, Tried),
                            {Frames + F3, T3};
                        false -> throw(Reason)
                    end
            end
    end;
pf([], _, Tried) -> throw({need, length(Tried), Tried}).
pf_do(L, Blocks, Tried) -> {L + maps:size(Blocks), [L | Tried]}.
%% u0 registers a catch handler and then has an instruction the lowering does not take (a receive): it stays interpreted, and the
%% catch table of the module must not keep a row for it, or the handlers of u1 and u2 would get the wrong tags
u0(F) -> try F() catch _:_ -> ok end, receive after 0 -> done end.
u1(F) -> try F() catch error:R -> {err, R} end.
u2(F) -> try F() catch throw:T -> {thrown, T}; error:R -> {error, R} end.
q1(F, A) when is_function(F, A) -> yes; q1(_, _) -> no.
%% select_val on many atoms and small integers, select_tuple_arity, map_get and is_map_key
sv1(a) -> 1; sv1(b) -> 2; sv1(c) -> 3; sv1(d) -> 4; sv1(e) -> 5; sv1(f) -> 6; sv1(g) -> 7; sv1(h) -> 8; sv1(i) -> 9; sv1(j) -> 10; sv1(k) -> 11; sv1(_) -> 0.
sv2(1) -> a; sv2(2) -> b; sv2(3) -> c; sv2(7) -> d; sv2(-4) -> e; sv2(100) -> f; sv2(1000000000000) -> g; sv2(_) -> z.
sv3({}) -> 0; sv3({_}) -> 1; sv3({_, _}) -> 2; sv3({_, _, _}) -> 3; sv3({_, _, _, _}) -> 4; sv3(_) -> other.
mg1(M, K) -> {maps:is_key(K, M), is_map_key(K, M), catch map_get(K, M)}.
mg2(M, _) -> {map_get(a, M), is_map_key(a, M), is_map_key(zz, M), catch map_get(zz, M)}.
%% send
sd1(P, M) -> P ! M.
sd2(N) -> P = self(), [P ! {m, I} || I <- lists:seq(1, N)], length([x || _ <- lists:seq(1, N)]) + collect(N, 0).
collect(0, A) -> A;
collect(N, A) -> receive {m, I} -> collect(N - 1, A + I) end.
%% apply
ap1(M, F, A) -> M:F(A).
ap2(M, F, A) -> {M:F(A, A), M:F(A), done}.
ap3(F, L) -> apply(lists, F, L).
%% binary construction
bc1(X, Y) -> <<X:16/little, Y/binary, "ab", 3:5, (X + 1):8/signed, 1.5/float>>.
bc2(S) -> <<S/binary, 1>>.
bc3(X, N, B) -> <<X:N, B:N/unit:8-binary, 16#20AC/utf8, X/utf16-little, X/utf32>>.
bc4(L, Acc) -> bc4l(L, Acc).
bc4l([], Acc) -> Acc;
bc4l([H | T], Acc) -> bc4l(T, <<Acc/binary, H:16, "x">>).
bc5(L, _) -> << <<(X + 1)>> || <<X>> <= L >>.
bc6(N) -> <<0:N, 1:3, -1:12, (1 bsl 70):80, 3.25:32/float, 7.5:64/float-little, (N * 2):8/native>>.
bc7(A, B) -> <<A:8/binary-unit:1, B/bitstring>>.
bc8(X, Y) -> <<X/float, Y:2/binary-unit:8, (X * 2)/float-big>>.
bc9(L) -> iolist_to_binary([<<I:8, (I * 2):16/little>> || I <- L]).
%% binary matching
bs1(<<A, B, Rest/binary>>) -> {A, B, Rest}; bs1(_) -> no.
bs2(<<"GET ", P/binary>>) -> {get, P}; bs2(<<"PUT ", P/binary>>) -> {put, P}; bs2(_) -> other.
bs3(<<A:16/little, B:32/big-signed, C:3, _:5, T/bitstring>>) -> {A, B, C, T}; bs3(_) -> no.
bs4(B) -> bs4(B, 0). bs4(<<>>, N) -> N; bs4(<<X, R/binary>>, N) -> bs4(R, N + X); bs4(_, _) -> bad.
bs5(<<C/utf8, R/binary>>) -> [C | bs5(R)]; bs5(<<>>) -> []; bs5(_) -> bad.
bs6(<<N:8, B:N/binary, R/binary>>) -> {B, R}; bs6(<<N:8, _:N/unit:8, _/binary>>) -> short; bs6(_) -> no.
bs7(<<A:64/unsigned, B:100, _/binary>>) -> {A, B}; bs7(<<A:7, _:1, R/binary>>) -> {A, R}; bs7(_) -> no.
run() -> ok.
