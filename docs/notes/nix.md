# `nfcxx nix`: a user-space Nix

`nfcxx nix ...` does what the `nix` command does with flakes, without root, without a daemon that must run and without `/nix` on the host. The
tool is `build/nfcnix` (C++20, `tools/nix`), built by the first run (`scripts/nfcxx-nix.rb`). It needs ninja, CMake, a C++20 compiler and the
development files of liblzma to build. SQLite, zstd and libcurl with AWS-LC and nghttp2 are the repository's own bundles (`scripts/setup-sqlite.rb`,
`scripts/setup-zstd.rb`, `scripts/setup-curl.rb`: pinned releases, compiled with the host's gcc and linked in), so the first build also needs
`curl`, `unzip` and a network, and takes about a minute and a half. `git`, `tar` (`unzip` for zip files, `hg` for Mercurial) to run. Linux only.

```
nfcxx nix run nixpkgs#hello
nfcxx nix develop            # the devShell of the flake here; -c CMD runs a command in it
nfcxx nix develop --build    # a phase of its build; also: --unpack --configure --check --install --installcheck --phase NAME
nfcxx nix-shell -p dosfstools mtools --run "mkfs.vfat --help"
nfcxx nix build .#pkg        # ./result
nfcxx nix flake lock         # also: show metadata update check init new archive prefetch prefetch-inputs clone
nfcxx nix registry add n ~/x # also: list remove pin resolve
nfcxx nix enter -- ./result/bin/prog
nfcxx nix bundle nixpkgs#hello   # one file that runs without a store; --bundler FLAKE, -o LINK
nfcxx nix-build -A hello '<nixpkgs>'   # also: nix-instantiate, nix-store, nix-hash, nix-copy-closure, nix-prefetch-url, nix-collect-garbage
nfcxx nix-channel --add https://channels.nixos.org/nixos-unstable nixpkgs && nfcxx nix-channel --update
nfcxx nix-env -iA nixpkgs.hello            # also: -u, -e, -q, -qaP, --rollback, ...
```

Installed packages (`nix profile` or `nix-env`, one of them for each profile):

```
nfcxx nix profile add nixpkgs#ripgrep nixpkgs#jq     # also: remove, upgrade, list, history, rollback, wipe-history
export PATH="$HOME/.local/share/nfcxx/nix/bin:$PATH" # in the shell's start file
rg pattern
```

A link named `nix`, `nix-shell`, `nix-build`, `nix-instantiate`, `nix-store`, `nix-prefetch-url`, `nix-hash`, `nix-copy-closure`, `nix-collect-garbage`,
`nix-env`, `nix-channel` or `nix-daemon` to `build/nfcnix` works as the command itself.

`develop`, `shell` (`env shell`), `run` and `enter` take `--ignore-env` (`-i`) with `--keep-env-var NAME` (`-k`), `--set-env-var NAME VALUE`
(`-s`) and `--unset-env-var NAME` (`-u`). `develop` and `print-dev-env` take `--redirect INSTALLABLE DIR`: DIR in place of that package's store path.

### `nix-shell`

- `nix-shell -p EXPR...`: packages, as expressions with the attributes of `<nixpkgs>` in scope. `nix-shell [FILE] [-A ATTR]`: the derivation of
  `shell.nix`, else `default.nix`; `-E EXPR`, a `.drv` file. `FILE` may be the URL of a tarball, `channel:NAME` or `flake:REF`.
- `--run CMD`, `--command CMD` (stays when CMD ends with `return`), `--pure` with `--keep NAME`, `-I`, `--arg`, `--argstr`.
  `NIX_BUILD_SHELL` is the shell.
- `<nixpkgs>` is what `NIX_PATH` or `-I` says. Without a `NIX_PATH` it is the channel `nixpkgs` of `nix-channel`, else the
  flake registry's `nixpkgs`.
- It is `develop` underneath: stdenv's setup runs once in a build, whose result is kept, not in each new shell. The environment has the derivation's
  own `name` and output paths. Files of `passAsFile` are not there. When the builder is not a bash, the inputs are built and the shell, the
  bash of `PATH`, has the derivation's attributes.

### Scripts

```
#!/usr/bin/env nix-shell                      #!/usr/bin/env nix
#! nix-shell -i python3 -p python3            #! nix shell nixpkgs#python3 --command python3
```

They need `nix-shell` or `nix` on the PATH: `ln -s .../build/nfcnix ~/bin/nix-shell`. The interpreter gets the script and its arguments.
Lines `#! nix-shell` may be anywhere and are quoted as for a shell; `FILE` is from the script's folder, other relative paths from the
current one. Lines `#! nix` follow the first line, with only comments between, and quote with double backquotes; relative flakes and files are
from the script's folder. The program runs in the current folder.

### `repl`

`nfcxx nix repl [REF#ATTR]...`, `-f FILE`, `--expr E`: stock Nix's commands (`:?` lists them) and layout of values. Input that is not finished
goes on in the next line; `a = 1; b = 2` gives several names. The line editor is the tool's own (`tools/nix/lineedit.cpp`): Emacs keys, completion
with Tab (names, attributes, commands, files), search with Control-R, history in `~/.local/share/nix/repl-history`, which stock Nix uses too.
Control-C stops an evaluation. `:u`, `:sh` and `:i` are the commands `shell`, `develop` and `profile add`, `:doc` of a built-in links to the manual.
A list or set whose only element fails is shown with the error in it; stock Nix stops there.
It is the one command that collects garbage while it runs (`nfcast-nix.md`, "The collector"): what no name refers to is freed.

### The debugger

`--debugger`, with any command that evaluates, opens the `repl` where an error is made or `builtins.break` is called, with the names in scope
there. Its commands are stock Nix's: `:bt` lists the calls, `:st N` goes to one of them, `:env` shows its names, `:s` goes to the next call, `:c`
goes on and `:q` ends the evaluation. Settings: `ignore-try` (not for errors that `builtins.tryEval` catches), `debugger-on-trace`,
`debugger-on-warn`. The calls are those of functions, `let`, `with` and files; stock Nix also lists each attribute that is evaluated.

## How it works

- **The store** is a directory of the user: `$NFCXX_NIX_STORE`, `--store DIR` or `~/.local/share/nfcxx/nix`, with `nix/store` and
  `nix/var` inside. The process enters a user and mount namespace, builds a root of bind mounts of the host's directories and binds
  that directory at `/nix`. Store paths, and so derivation hashes and everything in the binary cache, are those of a normal
  `/nix/store`. The layout and the database are Nix's: stock Nix opens it with `--store local?root=DIR`.
- **Host programs** (git, tar) are run by a second process that stays outside the namespace (`host.cpp`): they see the
  host as it is, with the user's proxy, certificates and Git configuration.
- **Downloads** are made by one more process outside ("Downloads" below).
- **A host that has a `/nix/store`** keeps it: programs started by `run`, `shell`, `develop` and `enter` see both.
- **Evaluator**: nfcast-nix (`lib/ast/nix`, `nfcast-nix.md`), the lazy member of the nfcast family. `builtins.cpp` is its host: the builtins that know
  the store, the settings, and which files an expression may read.
- **Flakes** (`scripts/nfcxx-nix-{ref,registry,fetch,git,hg,lock}.rb`, `fetch.cpp`, `flake.cpp`): `github:`, `gitlab:`, `sourcehut:`, `git+...`,
  `hg+...`, `path:`, `tarball+`, `file+`, `http(s)` and registry names; `follows`, relative path inputs, overrides, lock file version 7. A
  GitHub branch is resolved by the commit id in its archive, not by the API: no rate limit, no token. The archives of one flake's inputs
  are downloaded at the same time (`download.cpp`, at most `max-substitution-jobs`) and handled in the order of their names.
- **Building** (`build.cpp`): narinfos are asked for all at once, for each level of the graph; signatures are checked against
  `trusted-public-keys`. A build runs in namespaces of its own (user, mount, PID, IPC, UTS, network) as uid 1000 with its input
  closure read-only and nothing else of the host; a fixed-output derivation keeps the network. Every build is sandboxed:
  `sandbox = false` is ignored and `__noChroot` refused.
- **develop** (`scripts/nfcxx-nix-develop.rb`) builds a copy of the derivation whose script (`nfcxx-nix-develop-env.bash`) sources
  stdenv's setup and writes the variables and functions as JSON, as Nix does.
- **profile** (`scripts/nfcxx-nix-profile.rb`): a content-addressed tree of links with Nix's `manifest.json` (version 3). Its generations
  and the scripts for its programs are in `profile.cpp` ("Profiles").
- **Ruby parts**: `profile`, `develop`, flake references, fetching and lock files are Ruby, in one process that nfcnix starts inside
  the namespace when it first needs it (`helper.cpp`, `scripts/nfcxx-nix-helper.rb`). The Nix language, transfers, hashing, builds and
  the store's database stay in C++. The two sides call each other with JSON lines over two pipes, and a call may lead to one the
  other way (`scripts/nfcxx-nix-host.rb` has the protocol): locking asks for a `flake.nix` to be evaluated, which may fetch. The
  Ruby runs as a native program compiled by mrbbc when that build is fresh
  (`bundle exec ruby scripts/setup-mrbbc-scripts.rb --script=nfcxx-nix-helper`), else under Ruby, about 20 ms slower for each command;
  `NFCXX_NIX_BACKEND=auto|ruby|mrbbc` picks. Locked inputs that are in the store, and commands without a flake, do not need it.
- `nix.conf` (`/etc/nix`, `~/.config/nix`), `NIX_CONFIG` and `--option` are read.
  `config show [NAME] [--json]` prints those that do, with the secrets of `access-tokens` left out (stock Nix shows them); see "Settings".

## Git

Git inputs, `builtins.fetchGit` and `fetchTree { type = "git"; }` take Nix's options (`scripts/nfcxx-nix-git.rb`), as attributes or in
the reference (`git+https://...?submodules=1&lfs=1`):

- `ref`, `rev`, `allRefs`, `shallow` (the default for `fetchTree`, whose result then has no `revCount`), `name` (`fetchGit` only).
- `submodules`: recursively, from the URLs in `.gitmodules`, relative ones too. A repository on this computer gives the commits that its
  own checkouts have, pushed or not. A remote repository cannot name a submodule by a local path.
- `lfs`: files that `.gitattributes` gives to Git LFS are downloaded in place of their pointers, over HTTP(S) (with Git's credentials when the
  server asks) or for `ssh://` where `git-lfs-authenticate` says; for a local repository they come from `.git/lfs`. `git-lfs` itself is not needed.
  Each is compared with the SHA-256 in its pointer. `.lfsconfig` is not read.
- `exportIgnore`: leaves out what `.gitattributes` marks `export-ignore`. The default for `fetchGit` without submodules, as in Nix.
- `verifyCommit`, `publicKey` with `keytype`, `publicKeys`: the commit must have an SSH signature by one of these keys (`ssh-keygen` checks it).
  GPG signatures and the keys of the user's own configuration do not count. Uncommitted changes are an error then.
- `inputs.self.submodules` and `inputs.self.lfs` in a `flake.nix`: how the flake itself is to be fetched; both win over the reference.

Files are always those of the commit, without line-end conversion or filters.

## Mercurial

`hg+https://`, `hg+http://`, `hg+ssh://`, `hg+file://`, `type = "hg"` and `builtins.fetchMercurial` use the host's `hg`
(`scripts/nfcxx-nix-hg.rb`). `ref` is a branch, a tag, a bookmark or the start of a changeset's id, `rev` a whole id. Files, hashes, `revCount`,
lock files and `--commit-lock-file` are stock Nix's. A local repository with uncommitted changes gives its tracked files as they are.
Subrepositories are not fetched, as in Nix.

- A repository's own `.hg/hgrc` is not read, so its hooks, extensions and aliases do not run; stock Nix runs them. The user's configuration is. Only
  the commit of `--commit-lock-file`, in the user's own repository, runs its hooks.
- URLs, `ref` and `rev` cannot become options of `hg` or `ssh`: anything but a plain name or a URL of the kinds above is an error.
- The `ref` in a lock file is the branch of the changeset. Stock Nix writes that or the `ref` asked for, depending on what it has in its cache.

## fetchClosure

`builtins.fetchClosure { fromStore; fromPath; toPath; inputAddressed; }` (`closure.cpp`, feature `fetch-closure`) copies a path and all that it
refers to from an `http(s)` cache. With another `toPath` the closure is rewritten to content-addressed paths on its way into the store, and has to
end up there: that needs no signature. `toPath = ""` is an error that says what to write. The paths of the cache do not get into the store then.

## The old commands

`old.cpp`, `nixstore.cpp`, `nixops.cpp` and `show.cpp`: `nfcxx nix-build ...`, `nfcxx nix nix-build ...` or a link of that name. Output, names
of links and exit codes are stock Nix's: 100 when a builder failed, 101 when it took too long, 102 for a wrong hash of a fixed output, 104 when
`--check` gives another result, and these combined with `-k`. The `nix` commands end with 1.

- `nix-build`, `nix-instantiate`: `[FILE|URL|<name>]...`, `-A`, `-E`, `-I`, `--arg`, `--argstr`, `--arg-from-file`, `--arg-from-stdin`, `--dry-run`,
  `--repair`; `-o`, `--no-out-link`, `--check`; `--add-root`, `--eval` with `--strict`, `--json`, `--raw`, `--xml` (`--no-location`); `--find-file`.
  `--eval --json` evaluates everything, also without `--strict`. `--parse` prints an expression in Nix's own form.
- `nix-store`: `-r` (`--check`, `--repair`, `--ignore-unknown`, `--no-output`), `-q` with all of Nix's questions, `--add`, `--add-fixed`,
  `--print-fixed-path`, `--dump`, `--restore`, `--export`, `--import`, `--gc` (`--print-roots`, `--print-live`, `--print-dead`, `--max-freed`), `--delete`,
  `--verify`, `--verify-path`, `--repair-path`, `--check-validity`, `--optimise`, `--read-log`, `--print-env`, `--dump-db`, `--load-db`,
  `--register-validity`, `--generate-binary-cache-key`, `--init`, `--stdin`; `--serve` ("Other machines").
- `--import` takes paths without a signature and says nothing about their origin, as Nix does for who may write to the store: here that is
  always so. `--import`, `--load-db` and `--register-validity` check names, hashes' lengths, references, and that a derivation names its own outputs.
  `--load-db` wants the files to be there, and does not compare them with the hash (`--verify --check-contents` does).
- `nix-hash`: `--type` (md5, sha1, sha256, sha512), `--flat`, `--truncate`, `--base16|32|64`, `--sri`, `--to-base16|32|64`, `--to-sri`.
- `nix-copy-closure [--to|--from] [USER@]HOST PATH...`: `copy` over `ssh://`, without signatures; `--gzip`, `-s`, `--include-outputs` (which stock Nix
  2.34 takes and ignores). `--dry-run` is an error; stock Nix takes it and copies.
- `nix-prefetch-url`: `--type`, `--name`, `--print-path`, `--unpack`, `--executable`, an expected hash; `-A ATTR [FILE]` takes the first of the
  `urls` there; `mirror://NAME/FILE` uses the list in `<nixpkgs>`, one place after the other (stock Nix tries the first only).
- `nix-collect-garbage`: `-d`, `--delete-older-than`, `--max-freed`, `--dry-run`.
- Settings are options of all of them (`--timeout 60`, `--no-keep-outputs`). `timeout`, `max-silent-time` and `max-build-log-size` count in `nix.conf`
  and for the `nix` commands too, and are sent to `ssh://` builders. `--no-sandbox` has no effect, with a warning.
- `nix-env`, `nix-channel`: "nix-env and nix-channel".
- `nix-build --run-env` is `nix-shell`, as in stock Nix.

## Profiles

A profile is a link `PATH` to its current generation `PATH-N-link`, which is a link to a store path (`tools/nix/profile.cpp`). `nix profile`,
`nix-env` (`-p`, `$NIX_PROFILE`), `nix develop`, `print-dev-env` and `nix build` take `--profile PATH`.

- Without it they use the store's own, `/nix/var/nix/profiles/profile`. `nix-env --switch-profile PATH` picks another one for this store, for
  `nix profile` too. It is kept as `/nix/var/nix/current-profile`; `~/.nix-profile`, which stock Nix changes, stays as it is.
- `PATH` may be anywhere. Below `/nix` it is a path of the store's directory, so `/nix/var/nix/profiles/x` is `STORE/nix/var/nix/profiles/x` on the
  host. Elsewhere its links point to `STORE/nix/store/...`, and each generation is a garbage collector root.
- The programs name `/nix/store/...`, which only the namespace has. So those in `bin` of the current generation get scripts that run them
  through `enter` (about 20 ms per start); arguments, standard streams, signals and the exit code pass through. The scripts are in `STORE/bin` for
  the profile in use, and in `PATH-bin` for each other than the store's own. They name `build/nfcnix` by its path: after moving the checkout,
  change the profile once more.
- `nix-env` writes `manifest.nix` and `nix profile` `manifest.json`. As in stock Nix, `nix-env` refuses a profile of `nix profile`, and `nix profile`
  takes one of `nix-env` over at its next change: names and paths stay, but not where they came from, the priorities and other outputs than `out`.
- `nix-collect-garbage -d` and `--delete-older-than Nd` delete old generations of all profiles in the store's directory and of those elsewhere that are
  still in their place; stock Nix leaves the latter alone. What was current N days ago stays, as in Nix.

## nix-env and nix-channel

`tools/nix/env.cpp`; `env.sh` compares with stock Nix. Not said otherwise, output, exit codes, `manifest.nix` and the store paths of profiles
and channels are stock Nix's.

- `nix-env`: `-i` (names, `-A`, `-E`, store paths, `--from-profile`; `-r`, `-P`, `-b`), `-u` (`--lt`, `--leq`, `--eq`, `--always`), `-e`, `--set`, `--set-flag`, `-q` with
  all its columns, `--json` and `--xml`, `-S`, `-G`, `--rollback`, `--list-generations`, `--delete-generations`; `--dry-run`, `-f`, `-I`, `--arg`, `--argstr`,
  `--system-filter`.
- Without `-f` the packages are those of the channels and of `~/.nix-defexpr`, which is only read. Its links `channels` and `channels_root`
  lead to stock Nix's profiles and are passed over.
- `-qa` of nixpkgs evaluates all of it each time (24 seconds here, stock Nix 34). Packages of one name can come in another order than stock Nix's.
- `nix-channel`: `--add`, `--remove`, `--list`, `--update`, `--list-generations`, `--rollback`. The list is stock Nix's file, `~/.nix-channels`; the channels
  are the profile `/nix/var/nix/profiles/channels` of the store. Without a `NIX_PATH` they are the search path, in `nix ... --impure` too.
- `--update` always asks the server; stock Nix may take what it got in the last hour. `--update NAME` also gets channels that were never fetched, where
  stock Nix fails. A tarball with more than one entry, or with a link as its only one, is refused.

## Git's hashes

With the feature `git-hashing`, `outputHashMode = "git"` (fixed and content-addressed outputs), `store add --mode git` and `hash path --mode git` name a
file or folder by the id that Git has for it as a blob or tree, with `sha1` or `sha256` (`gitHash` in `store.cpp`). Unlike in Git, empty folders
count. Such a path refers to no others. `hash path` has `--mode nar|flat|git` and `--algo`. `builtins.path` has no such mode in Nix 2.34 either.

## Registries

`scripts/nfcxx-nix-registry.rb`. A name such as `nixpkgs` is looked up in what `--override-flake FROM TO` and `--inputs-from FLAKE` (its locked
inputs, by their names) say, then in `~/.config/nix/registry.json`, `/etc/nix/registry.json` and the global registry (`flake-registry`), again
until nothing matches. As in Nix, names in a `flake.nix` do not see the user's and the system's file. `--no-use-registries` (or
`use-registries = false`) makes every name an error, also those of the two flags.

`registry add`, `remove` and `pin` change the user's file, or `--registry FILE`. They refuse a file that they cannot read, where stock Nix
replaces it. `pin` keeps the `dir` of the reference that it pins to, which stock Nix loses when that is not the first argument.

`--reference-lock-file FILE` is read, and `--output-lock-file FILE` written, in place of the flake's `flake.lock`.

## Downloads

`web.cpp`: a process that the host agent starts for the first download of a command, with the bundled libcurl. It serves all downloads and uploads
of the command (caches, flake inputs, S3, `fetchurl`) from one loop, so connections and TLS sessions are kept between them; the program `curl` is
not run and `~/.curlrc` not read. It ends with the command.

- HTTP/2 where the server has it, TLS 1.2 or later by AWS-LC, which is also this tool's libcrypto. Small files share a connection; an archive has a
  connection for itself while it comes. Over the proxy of the machine where this was measured, `copy` of the closure of git (87 paths, 103 MiB)
  took 2.0 s (medians of a time that varies a lot; 3.1 s with processes of `curl`, 4.2 s with all archives on one connection) and half of the CPU
  time.
- An archive that breaks off goes on where it was (a range request; from the start when the server knows none). `download-attempts` tries for
  broken connections, timeouts and the statuses 408, 429, 500, 502, 503, 504, 522 and 524, after 1, 2, 4... seconds or what `Retry-After` says.
- A reader that is slower than the network pauses its own transfer only.
- Settings: `http-connections` (25; for the small files and for the archives), `http2`, `connect-timeout`, `netrc-file`, `ssl-cert-file` (else `NIX_SSL_CERT_FILE`,
  `SSL_CERT_FILE`, `CURL_CA_BUNDLE`, or the system's file). Proxies come from `http_proxy`, `https_proxy`, `all_proxy` and `no_proxy`.
- Not there: internationalised host names in their Unicode form, Kerberos and NTLM.
- The libraries are pinned in `scripts/setup-curl.rb`, so their security fixes come by moving the pins there. AWS-LC is taken from the
  archive of its Rust crate, whose files are those of the release (compared for 5.16.0) without 150 MB of test vectors.

## Private inputs

- `access-tokens` and `extra-access-tokens`, in `nix.conf` (best in a file of mode 600 that it has an `!include` for), `NIX_CONFIG` or on the
  command line: `HOST[/OWNER[/REPO]]=TOKEN ...`, where the longest match counts. For `github:` (the archive then comes from the API),
  `gitlab:` (`OAuth2:TOKEN` or `PAT:TOKEN`) and `sourcehut:`.
- `netrc-file` (`/etc/nix/netrc`): names and passwords of hosts for all downloads of nfcnix, binary caches too (not S3). libcurl reads it.
- Git inputs use Git's credentials, and so does `flake clone`.

A token stays in nfcnix (`download.cpp`) and its download process: it is in no argument, message, lock file, cache or store
path, and the Ruby part only learns that there is one. It is sent to the server that it is for, and after a redirect only when scheme, host and port are the
same; a redirect to something other than https is an error. Stock Nix sends a `PAT` on to the server of the redirect. The entries of the netrc file are
libcurl's business: it matches host names, whatever the port.

## The store's commands

`tools/nix/storecmd.cpp`, `copy.cpp` and `search.cpp`. Output and exit codes are stock Nix's unless said otherwise here.

- `search INSTALLABLE REGEX... [--exclude RE] [--json]`: evaluates the packages each time, as there is no evaluation cache. The evaluator frees
  nothing, so large sets are evaluated in child processes, 512 attributes in each, after a sample in the parent of what many packages use. All of
  nixpkgs takes 13 seconds and 3 GB of memory on 4 cores (in one process 32 seconds and 8 GB). A child that would write to the store, or needs
  the host or the Ruby part, gives up, and the parent does its attributes. Name a set to be faster (`nixpkgs#python3Packages`).
- `why-depends A B [--all] [--precise] [--derivation]`, `path-info [-r] [-s] [-S] [-h] [--sigs] [--json] [--all]`,
  `store diff-closures A B`, `store ls|cat|dump-path|path-from-hash-part|info`.
- `store verify [--all] [-r] [--no-contents] [--no-trust] [--sigs-needed N]`: the exit code is the sum of 1 (contents changed), 2 (not
  trusted) and 4 (cannot be checked). The paths in progress are shown with `-v` only. `store repair` takes a changed path from a binary
  cache, or builds it again; the new files take the place of the old ones by a rename.
- `store delete PATH... [--ignore-liveness]`: deletes all the paths, or none if a root, a running program, another path or a process that has it
  locked needs one of them. `--ignore-liveness` ignores the roots and running programs, not the rest. `store gc --max SIZE` stops after
  that much; files that `store optimise` linked count only at the end, so it can delete more.
- `store add [--mode nar|flat|text|git] [--hash-algo A]`, `store prefetch-file [--executable] [--unpack] [--expected-hash H] [--hash-type A]`.
- `copy --to|--from STORE`: a binary cache in a directory (`file://DIR?compression=xz|zstd|none&secret-key=FILE`, the parameters with `--to`
  only), on the web (`https://`, `http://`; with `--to` by PUT, with the name and password of `netrc-file`) or in S3 (below), another store's directory
  (`DIR`, `local?root=DIR`; a second `nfcnix` works there), or another machine (`ssh://`, `ssh-ng://`, below). With both `--from` and `--to`
  the paths go from one to the other and not into this store. The receiving store wants a signature by a key in `trusted-public-keys`, also for
  what was built here, unless the path is content-addressed; `--no-check-sigs` or `require-sigs = false` turn that off. As in Nix, binary caches
  and `ssh://` machines take paths without a signature. `store sign -k FILE`, `key generate-secret --key-name N` and
  `key convert-secret-to-public` make signatures; a secret key is only read from a file or standard input.
- For installables in general: `--stdin`, `--arg-from-file N FILE`, `--arg-from-stdin N`; for JSON `--pretty` and `--no-pretty`;
  `eval --write-to PATH` and `--read-only`; `profile remove|upgrade --regex RE`.

### Programs of other users

The garbage collector finds what running programs use in `/proc`, which shows it all only when it runs as root. Without root it sees no more than the
command lines of programs outside of its own user namespace, not their mappings and environments. `store roots-daemon`, run by root, tells it the rest: `--store 'local?root=DIR&use-roots-daemon=true'` asks it at `/nix/var/nix/gc-roots-socket/socket` of that store, and is an error
when nobody answers. The protocol is stock Nix's: each path and a zero byte.

### `--eval-store`

`build --eval-store DIR` evaluates with the store in `DIR`, copies the derivations and their sources to the store of the command and builds there;
the links name that store. What an evaluation itself has to build is built in `DIR`. `run`, `shell`, `develop` and `print-dev-env` evaluate and copy
in the same way, and then go on as the same command on the other store: the program sees that store at `/nix`, not `DIR`. Only a content-addressed
derivation cannot be run like that, as the evaluation does not learn its path. Without it an evaluation always uses the store of this command,
also when `--store` is another machine: then only what has to be built goes there, which is stock Nix's `--eval-store auto --store ssh-ng://...`.
`nix-build` and `nix-instantiate` take it too (`nix-build` without `--dry-run`, `--check` or content-addressed derivations); `nix-shell` does not.

### Stores elsewhere

`--store URI` for a store that is not a directory here (`tools/nix/elsewhere.cpp`): another machine (`ssh://`, `ssh-ng://`), a daemon of this host, or
a binary cache (`file://`, `https://`, `http://`, `s3://`).

- `daemon` is the host's own `/nix`, by its daemon's socket (`NIX_DAEMON_SOCKET_PATH`), or without a daemon by the host's `nix-daemon --stdio`;
  `unix://SOCKET` is another socket. Both are also for `copy --to` and `--from`: `nfcxx nix copy --from daemon PATH` takes what a stock Nix has.
- `path-info`, `store info|ls|cat|dump-path|verify|sign|copy-sigs|copy-log` and `log` ask or change that store. `ls`, `cat` and `verify`
  read the whole archive of the path (`.ls` files of caches are not used).
- `build` evaluates here, copies the derivations there and has them built there (not in a cache). The outputs stay there: there is no `result`.
- `copy` has it for the end that is not named. Other commands are an error; what only evaluates uses the user's own store in any case
  (`--eval-store auto`, the only one).
- `store copy-log --from|--to STORE`, `store copy-sigs -s STORE`; `log` asks the caches too. Logs cannot be read from other machines and daemons:
  their protocols have no such question.

`nar ls|cat|pack`, `realisation info`, `config check`. `upgrade-nix` is an error: the tool is updated with the repository.

### Settings

All of stock Nix's are known (`tools/nix/settings.cpp`), in `nix.conf` and as flags of every command: `--NAME VALUE`, `--NAME` and `--no-NAME` for
those that are on or off, `--extra-NAME VALUE` for lists. A name that nobody knows is a warning, a value that does not fit an error.
`config show --json` has the defaults too. Besides the usual ones these have an effect: `timeout`, `max-silent-time` and `max-build-log-size` (a build over
one of them is stopped, with all that it started), `log-lines`, `secret-key-files` (what is built here is signed), `post-build-hook` (a program of the
host that gets `DRV_PATH`, `OUT_PATHS` and `NFCXX_NIX_STORE`, so that an `nfcxx nix copy` in it finds the store; its output is shown with `-L` or when it
fails), `keep-derivations` (on, as in Nix) and `keep-outputs` for the garbage collector, `tarball-ttl`, `connect-timeout`, `download-attempts`,
`commit-lock-file-summary`, and `bash-prompt`, `bash-prompt-prefix` and `bash-prompt-suffix` for `develop`. A flake's own `nixConfig` may
set the last four without `--accept-flake-config`. The older names of settings (`build-timeout`, `gc-keep-outputs`, ...) work.

- Evaluation: `restrict-eval` with `allowed-uris` (files only of the search path and the store), `allow-import-from-derivation`,
  `trace-import-from-derivation`, `eval-system`, `nix-path`, `max-call-depth`, `trace-verbose`, `trace-function-calls`, `abort-on-warn`, the `lint-*`
  settings, `eval-profiler` with its file and frequency, and those of the debugger.
- Builds: `repair` as `--repair`, `print-missing`, `keep-build-log`, `sandbox-build-dir`, `sandbox-dev-shm-size`, `build-dir`, `impure-env`,
  `hashed-mirrors`, `pre-build-hook`, `diff-hook` with `run-diff-hook`, `always-allow-substitutes`, `auto-optimise-store`.
- `min-free` and `max-free`: garbage is collected when a command that builds starts, not during builds, and only when no other process uses the store.
- Downloads: `user-agent-suffix`, `stalled-download-timeout`, `download-speed`. Flakes: `use-registries`, `allow-dirty`, `allow-dirty-locks`.
- Known but without effect, since there is nothing here that they would change: `compress-build-log`, `filter-syscalls`, `use-cgroups`,
  `auto-allocate-uids`, `fsync-*`, `sync-before-registering`, `narinfo-cache-*`, `eval-cache`, `use-xdg-base-directories`, `plugin-files`,
  `allowed-users`, `store` in `nix.conf` (use `--store` or `NFCXX_NIX_STORE`).

### Log formats

`--log-format` is `raw`, `bar` or `internal-json`, and `raw-with-logs` or `bar-with-logs` with the lines of builds, as `-L`. `bar`, a line with what
goes on, is the default of the `nix` commands on a terminal; the old commands print `raw`. `multiline` is `bar`. `internal-json` gives the
builds, their phases and log lines, copies with how much of them is done, transfers over the network, and messages, as programs like `nom` read
them. `json-log-path` writes the same to a file.

## Other machines

`remote.cpp` (the client), `serve.cpp` (the server), `builders.cpp`. The other side can be a stock Nix or this one.

- `ssh://[USER@]HOST[:PORT]` for `copy --to` and `--from`, in `substituters` and in `builders`: Nix's "serve" protocol (2.7; 2.5 and later
  are understood) with `nix-store --serve --write` there, by the host's own `ssh`: the user's configuration, keys, agent and `known_hosts`
  count, and so does `NIX_SSHOPTS`. Parameters: `remote-program` (several words are possible: `sudo nix-store`), `remote-store`, `ssh-key`,
  `compress`, `base64-ssh-public-host-key` (then that key and no other is accepted). Host keys are checked as ssh is set up to; nothing here
  turns that off. `copy --substitute-on-destination` has the other machine take what it can from its own substituters.
- `ssh-ng://`: the same with `nix-daemon --stdio` and the worker protocol (as 1.34; a Nix since 2.4 answers that). It checks signatures
  unless told not to by a user it trusts, and `--all` works. Realisations are sent and asked for too, which `ssh://` cannot.
- **A machine with only nfcxx** as the other side: a link named `nix-store` to `build/nfcnix` on the PATH that ssh gives there
  (`remote-program=/path/of/the/link` otherwise), so that `nix-store --serve [--write]` works; one named `nix-daemon` for `ssh-ng://`. Its store is that of the user who logs in
  (`~/.local/share/nfcxx/nix`), or `remote-store=DIR`. Who may start it with `--write` can add any path and have anything built, as with
  Nix: signatures are not asked for, only hashes. A client's limits for time, silence and log size of a build are kept.
- What another machine sends is checked before it is used: that names are store paths, that nothing came that was not asked for, sizes, the
  hash of each archive, and signatures as for a binary cache (outputs of a builder excepted). Its error messages are shown without control
  characters.

### Remote builders

`builders` (`/etc/nix/machines` by default, as in Nix) or `--builders`: machines separated by `;` or line ends, `@FILE` for a file, `#`
comments. The fields: URI (`ssh://` may be left out), systems, ssh key, jobs, speed factor, features, mandatory features, host key in
base-64; `-` is the default.

- A derivation goes to the machine with its system and `requiredSystemFeatures`, whose mandatory features it asks for, that has a job free
  and the least load for its speed. When all of these are busy it is built here if that is possible and `max-jobs` allows, else it waits.
  `preferLocalBuild` and builtin builders stay here, and so do `--rebuild` and `repair`. With `max-jobs = 0` nothing but builtin builders is
  built here.
- The inputs' closure is copied there, the derivation built, and its outputs copied back; `builders-use-substitutes` lets the machine get
  inputs from its own substituters. Outputs need no signature: naming a machine as a builder is trusting it. Their references must be inputs
  or outputs, and the contents of a fixed output must have its hash.
- The log is kept here (`nix log`) and shown with `-L`. A machine that cannot be reached is reported once and gets no more builds of this
  command.
- Jobs are counted for all processes on the store, by locks in `nix/var/nix/current-load`.
- Content-addressed and impure derivations go to machines with `ca-derivations` among their features, as in Nix, which must have the
  experimental feature on as well. The paths of the outputs are what the machine says; the contents must have the hash that such a path is made of.

### The daemon

`daemon.cpp`: the server of Nix's worker protocol, so that stock Nix (2.4 or later; checked with 2.34.6) works on this store. It is never
needed for `nfcxx nix` itself. `nfcxx nix daemon`, `nfcxx nix-daemon` and a link named `nix-daemon` to `build/nfcnix` are the same.

```
nfcxx nix daemon &       # listening on '/home/me/.local/share/nfcxx/nix/nix/var/nix/daemon-socket/socket'
nix build nixpkgs#hello --store unix:///home/me/.local/share/nfcxx/nix/nix/var/nix/daemon-socket/socket
nix copy --to ssh-ng://box ./result     # box starts "nix-daemon --stdio"
```

- **The socket** is in the store, or at `NIX_DAEMON_SOCKET_PATH`. Only the user who runs the daemon can connect (its mode, and the kernel's word on
  who is at the other end). One that a killed daemon left is replaced; a second daemon is an error. SIGTERM, SIGINT and SIGHUP end the daemon,
  its clients' builds and the socket. It stays in the foreground.
- **`--stdio`** serves one client on standard input and output, with the store of the user who logs in.
- **A process for each client**, so settings and failures are the client's own. When a client goes, its builds are stopped. What it was
  told about is kept from the collector until then, by a file in `temproots` as Nix's own processes have.
- **Trust.** A client is trusted if its user is in `trusted-users` (names, `@group`, `*`; read from the user's own `nix.conf`). When that is not
  set, the user who runs the daemon is, which is everyone who can connect. With `--stdio` the client is trusted, as in Nix: it could run any other
  command there. `--default-trust` asks `trusted-users` there too, `--force-trusted` and `--force-untrusted` decide it (stock Nix has these
  behind the feature `daemon-trust-override`). `--force-untrusted` is of use for a key that `authorized_keys` binds to that command.
- **A client that is not trusted** can build, add contents whose name is their hash, and add paths with a signature by a key in
  `trusted-public-keys`. It cannot add other paths, build an input-addressed derivation that it only describes, repair, add logs or roots,
  or change settings other than those that do no harm; of substituters it can choose among the daemon's. It cannot say what an output of a
  content-addressed derivation is without a trusted signature, which stock Nix lets it do.
- **What is checked** for everyone: names of store paths, sizes, the hash of each archive, content addresses, references, that a derivation's output
  paths are right, and that it is none of the obsolete requests, which end the connection with an error. Messages are sent without control
  characters.
- The daemon speaks version 1.35 of the protocol, to which newer clients go down. The experimental features are the daemon's, not the client's.
- `--daemon` and `--process-ops` are taken and change nothing.
  A client's `verify` reports paths that are gone and does not forget them.

### S3

`s3://BUCKET?region=&profile=&endpoint=&scheme=&addressing-style=` in `copy` and `substituters` (`webcache.cpp`), with `compression` and
`secret-key` for `--to`. Requests are signed by libcurl. `endpoint` is a host, with or without a port, or a
URL (stock Nix wants a URL when there is a port).

- Credentials: `AWS_ACCESS_KEY_ID`, `AWS_SECRET_ACCESS_KEY` and `AWS_SESSION_TOKEN`; else the profile (`profile=`, `AWS_PROFILE`, `default`)
  in `~/.aws/credentials` and `~/.aws/config`, also with a `credential_process`. A profile that uses SSO or a role is an error that says so;
  `aws configure export-credentials --format env` gives what works. The metadata services of EC2 and ECS are not asked. Without any
  credentials requests are not signed, for public buckets.
- The secret key and the token go to the download process only: they are in no argument, message, log, cache or store path. A redirect is
  not followed (the bucket is in another region, mostly).
- Objects are written by one PUT each: no multipart uploads, so none above 5 GB. `storage-class`, log and listing files are not supported.

## Content-addressed, impure and dynamic derivations

As in stock Nix, each needs its feature in `experimental-features` (nix.conf, `NIX_CONFIG`, `--extra-experimental-features`): `ca-derivations`,
`impure-derivations`, `dynamic-derivations`. Without it the attribute, or a derivation of that kind in the store, is an error.
`nix-command` and `flakes` are never asked for.

- **`__contentAddressed = true`**: the paths of the outputs come from their contents, so nothing knows them before the build. Strings have a
  placeholder (a hash of the derivation and the output's name) until then. A derivation that needs such an output is *resolved* first: the paths
  take the place of the placeholders and the input derivations, and that new derivation is built. If its outputs are there already, because the
  change of an input made no difference, nothing is built. An ordinary derivation on top of one has no paths of its own before, either.
- The builder writes to provisional paths. Afterwards the hash of each output is taken with zeros in place of its own hash part, and the hash
  parts of the outputs are replaced in all files, binary or not, by the final ones. Compressed files keep the provisional ones, as in Nix.
- What an output turned out to be is a *realisation*, in Nix's own tables, which are added to the database when the feature is first enabled.
  It goes away with the path. `copy` takes along those of the outputs that the command names (`realisations/*.doi` in a cache; an input that is
  not named has none there, as with stock Nix). With `secret-key` they are signed too, which stock Nix does not do.
- A realisation from a cache says which contents stand for a derivation, and a content address cannot prove that. Stock Nix accepts any; here a
  key in `trusted-public-keys` must have signed the realisation, or at least the path that it names (caches of stock Nix sign no more than that,
  and then the cache is believed about which of its signed paths it is). Otherwise there is a warning and a build. `require-sigs = false`
  turns that off.
- `build --rebuild` of a content-addressed derivation fails if the second build has other contents; stock Nix says nothing.
- **`store make-content-addressed [--json]`** copies installables and all they refer to, whose names are then those of their contents, so
  that another store takes them without signatures. No feature is needed. `--from` and `--to`
  take another store or cache; with `--to` the new paths stay in this store too, until garbage is collected.
- **`__impure = true`**: built anew by each command (once in it), with network access. Only impure and fixed-output derivations may depend on it.
- **Dynamic derivations**: a build may make a `.drv` (`outputHashMode = "text"`, a name that ends in `.drv`). `builtins.outputOf` gives an output of
  it, `DRV^out^out` names one on the command line, and both nest. `--dry-run` cannot list what is not made yet, and says so.

## Several processes, and stock Nix on the same store

Any number of `nfcxx nix` processes can use one store. Within one, `max-jobs` (`-j`; up to 4 by default) derivations are built and
`max-substitution-jobs` (16) paths downloaded at a time; evaluation is one thread. What two processes both need is built or downloaded once.
Profiles change under a lock, `flake.lock` is replaced as a whole, and a folder that changes while it is copied to the store is copied again.
Two commands that give one lock file different contents (`flake update a` and `flake update b`) are not merged: the last one wins.

The database is Nix's (schema 10), and so are the locks, so stock Nix and its daemon can work on the store at the same time
(`local?root=DIR`):

- `PATH.lock` beside a store path, while it is made. Downloads are registered in groups later, under the same locks again.
- `gc.lock`: shared by each of our commands while it runs, so no collector works meanwhile; a program that `run`, `shell` or `develop`
  started does not hold it. Our collector takes it alone, and keeps what the files in `temproots` list, which stock Nix's processes write,
  files that are locked, and folders in `builds` that are not ours (`nfcxx-*`).
- `db/big-lock`: shared, so that a newer Nix does not change the schema under a running command.

Our daemon (above) is one more such process. A store that only a daemon may write to (`/nix` of a multi-user installation) is used through it, with `--store daemon`.

## Checked against stock Nix 2.34.6

`tests/nix/run.sh` compares with recorded store paths, and with the `nix` on the PATH when there is one: derivation paths of nixpkgs
packages, byte-equal lock files, `flake show --json`, `derivation show`, the output of the store's commands, binary caches written by either, and
`nix store verify` of the store it wrote.
`locks.sh` goes through changes of inputs, overrides and updates; `locks.expected` is what stock Nix made of them.
`ca.nix` has the content-addressed, impure and dynamic derivations; their derivation paths, placeholders (`ca.expected`), output paths and
realisation ids are stock Nix's, and with `nix` there each builds from the other's store and cache.
`git.sh` does the same for the options of Git inputs, with a web server of its own (`lfs-server.rb`), and `registry.sh` for registries, `--inputs-from`,
other lock files and `flake clone`. `tokens.sh` shows which secret two servers of its own (`token-server.rb`, TLS) get to see, and looks for
secrets in the messages, the lock file and the store. `s3.sh` does the same with a server that checks S3 signatures (`s3-server.rb`), and has
stock Nix read our bucket and us read its.
`stores.sh` has `--eval-store` (for `run`, `shell` and `develop` too), `copy --profile`, `store make-content-addressed` between stores and the roots daemon.
`settings.sh` has the settings, log formats, hooks, restricted evaluation and the debugger, whose behaviour was compared with stock Nix by hand;
`settings.expected` is what this tool prints.
`web.sh` downloads from a server that breaks off, is busy, sends us around or says nothing (`web-server.rb`).
`ssh.sh` has an `ssh` of its own that runs the command on this computer with another store, and a real `sshd` when run as root: copies and
builds with stock Nix as the client and as the server, the choice of the machine for 26 settings as stock Nix made it, and a server that sends wrong answers.
`daemon.sh` has our daemon with this tool, stock Nix and `raw.rb`, which sends wrong requests, as clients: by a socket, by an `ssh` as above, not trusted,
several at once, killed while they build, and as a remote builder of stock Nix.
`hg.sh` is for Mercurial (skipped without `hg`), `store.sh` for the low-level old commands and Git's hashes (to record what stock Nix does it needs
root, for a `/nix` of its own), and `misc.sh` for `bundle`, `fetchClosure`, `flake metadata` with its fingerprints, and the old
commands. `env.sh` is for `nix-env`, `nix-channel` and `--profile`; to record what stock Nix does it needs root, for a layer over `/nix`.
`toml.json` has what stock Nix made of 358 TOML texts, with and without the feature `parse-toml-timestamps`.
`NIX_SRC=<checkout of NixOS/nix>` runs Nix's language tests. GNU hello rebuilt here equals Hydra's copy bit for bit.

## Limitations

- **Nothing in the store runs outside the namespace.** Its programs name `/nix/store/...` for their loader and libraries, which the
  host does not have: `./result/bin/x` fails from a normal shell; `nfcxx nix run`, `shell`, `develop` and `enter` run it, and
  so do the scripts of profiles. Of a profile only `bin` reaches the host: no man pages, completions or desktop files.
  `result` links point to the real directory.
- **User namespaces must be allowed.** Ubuntu 23.10 and later restrict them
  (`kernel.apparmor_restrict_unprivileged_userns`), as do some containers' seccomp profiles; root with `CAP_SYS_ADMIN` needs
  none. Inside, `sudo` and other setuid programs do not work, and files of other users appear as nobody's.
- **Not implemented** (each is an error): what "The old commands" names; `--eval-store` with a store that is not a directory, or with
  old commands other than `nix-build` and `nix-instantiate`; `flake clone` of a specific commit (stock Nix has none either).
  `copy --profile` needs a store that is a directory, as in stock Nix.
  `recursive-nix` (a builder that asks the store itself) is not there: it needs a daemon that shows a build only its own paths, and
  what the builder adds has to be mounted into its running sandbox.
- A realisation is not copied to `ssh://` stores, whose protocol has none, with a warning. `ssh-ng://` takes it.
- A folder that has the store in it cannot be copied to the store: a `path:` flake with `--store ./s` is refused. A Git repository that does not
  track the store can be a flake.
- `-i`, `-k`/`--keep` and `-u`/`--unset` are for the commands that start something (`develop`, `shell`, `run`, `enter`): there `-k` keeps a
  variable, elsewhere it is `--keep-going`.
- macOS (no namespaces). On arm64 Linux, CI runs the suites of `nfcxx nix` too, and builds the Nix package and the packages of `docs/notes/nix-package.md`.
- `flake = false` added to an input that is locked already takes effect at the next lock; stock Nix waits for an update of that input.
- A local Git repository without uncommitted changes gives the files of its commit, the same as from a server. Stock Nix takes the work tree:
  without the empty directories of submodules, and with converted line ends and LFS files, so its hash of such a repository can differ.
- `develop --PHASE` exits with 0 when the phase returns an error, as in Nix; only an `exit` in the phase shows. A phase that the environment does not
  have is an error here; Nix runs nothing. `print-dev-env --json` refuses `--redirect`, which Nix ignores there.
- Error messages say the same things in fewer words. A hash that does not match ends `nix build` with exit code 1, not 102.
