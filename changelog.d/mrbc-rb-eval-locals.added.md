mrbc_rb `--eval-locals` (`MrbcRb.with_options(eval_locals: true)`): a call `eval(string)` is compiled as
`eval(string, {name: name, ...})` with the local variables bound before it in its scope, so a host without bindings
(rpg-maker-clone's XP / VX engine) can let the evaluated source read them: `eval("actor.armor#{i}_id")`.
