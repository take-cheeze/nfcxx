%% Prints, for each .beam file given (after a line "== NAME"), one line per function in the shape of `beambc.rb --summary`:
%%   name arity entry-label instruction-count label-count
%% from OTP's own disassembler (beam_disasm:file/1), the oracle of the reader (tests/beambc/run.sh).
-module(oracle).
-export([main/1]).

main(Files) ->
    lists:foreach(fun one/1, Files),
    halt(0).

one(File) ->
    io:format("== ~ts~n", [filename:basename(File)]),
    {beam_file, _Mod, _Exports, _Attrs, _Comp, Code} = beam_disasm:file(File),
    lists:foreach(
      fun({function, Name, Arity, Entry, Is}) ->
              Labels = length([L || {label, L} <- Is]),
              io:format("~ts ~w ~w ~w ~w~n", [atom_to_list(Name), Arity, Entry, length(Is), Labels])
      end, Code).
