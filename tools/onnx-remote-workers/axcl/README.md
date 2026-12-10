# AXCL worker (`onnx-remote-axcl-worker`)

Moved from onnxsim's `tools/onnx-remote` (its README's "AXCL worker" section, below as it was at onnxsim b5e0c853, with the
heading levels kept). In nfcxx the build is against `3rd/onnx-remote-transport` instead of onnxsim's CMake target:

```sh
g++ -std=c++17 -O2 -I ../../../3rd/onnx-remote-transport -I /usr/include/axcl remote_axcl_worker.cpp \
  ../../../3rd/onnx-remote-transport/remote_transport.cpp -L/usr/lib/axcl -laxcl_rt -laxcl_sys -o onnx-remote-axcl-worker
```

The on-card checks are in `test/` (they use `tools/hexagon-llm/common/onnx_remote_client.py`); the syntax check without the SDK
is `../check.sh`. Where the text below says `-DONNX_REMOTE_AXCL=ON`, `tools/onnx-remote/...` or `test/...`, those are onnxsim's
paths of the time.

## AXCL worker

On a machine with the AXCL SDK, configure with `-DONNX_REMOTE_AXCL=ON`.
The resulting `onnx-remote-axcl-worker` accepts the `.axmodel` path as the
request operation. Each tensor must carry the model's exact ONNX dtype and byte
size: float32 travels in `data`; fp16, bf16, int8/int16/int32/int64 and the
other integer and double types travel as raw little-endian bytes in
`raw_data`. Outputs come back with the dtype the engine reports, so an LLM
layer's bf16 hidden state and KV cache round-trip unchanged:

```sh
cmake -S tools/onnx-remote -B build/onnx-remote \
  -DONNX_REMOTE_AXCL=ON -DAXCL_INCLUDE_DIR=/usr/include/axcl \
  -DAXCL_RT_LIBRARY=/usr/lib/axcl/libaxcl_rt.so \
  -DAXCL_SYS_LIBRARY=/usr/lib/axcl/libaxcl_sys.so
```

For the external compiler path, send `op=load_compiled`, an `artifact_id`, and
the `.axmodel` bytes once. The worker stores the artifact under `--cache-dir`;
later `op=run_compiled` requests may send only the same artifact ID. IDs are
restricted to filename-safe characters, and artifact publication is atomic.
This is the runner-side cache/load handshake used by the AX8850 path. A
stateless runner can skip the load operation and continue sending bytes with
each `run_compiled` request.

The worker answers `capabilities` as a non-graph compiled-artifact runner
(`load_compiled`, `run_compiled`, `run`, `io_info`, `unload`, `run_resident`,
`reset_state`), so ROS2/DORA
discovery can verify it and capability-gated dispatch can reject it when graph
execution is required. The manifest also carries `model_cache`, `max_loaded`,
the current `loaded` count, `resident_state` (whether `run_resident` can be
used: true unless `--no-cache`) and `row_copy` (`device` or `host`).

### Model cache

A model is loaded once and kept: the engine model, its context, the IO
description, the IO object and one device buffer per input and output stay
allocated between requests, so a request for a loaded model is an upload, an
execute and a download. That is what makes a host-side LLM decode loop usable
(31 models per token for a 30-layer model; see
`docs/axera-llm-rpc-decode.md`).

- The cache key is the model path exactly as the request spelled it (for
  `run_compiled`, the artifact's file under `--cache-dir`). Two spellings of
  one file are two entries.
- Each use checks the file's modification time and size; a model whose file
  changed or disappeared is unloaded and loaded again (or fails), never run
  stale. Re-sending bytes with `load_compiled` therefore replaces the model.
- `--max-loaded N` (default 64) bounds the number of loaded models; the least
  recently used one is unloaded to make room. If a load fails while other
  models are loaded (the card can run out of memory before `N`), the worker
  unloads least recently used models one at a time and retries. A path that
  is not a file fails at once and leaves the cache alone.
- A model whose upload, execute or download fails is dropped, so the next
  request loads it afresh. Request errors (input count, dtype, size) keep it.
- `--no-cache` restores the original behaviour: load, run and unload on every
  request. No resident state exists then (see below).
- SIGINT/SIGTERM unload everything and finalize the runtime before exiting.

With `Summary` or `Detailed` profiling a request that had to load the model
carries an `axcl_load` event; `Detailed` adds `axcl_upload` and
`axcl_download` around `axcl_execute`.

### `io_info`, `unload` and `run`

These three ops name their model by `artifact_id` (the cached artifact) or,
with an empty artifact ID, by a path sent as UTF-8 text in the request's
`model` bytes, since the op field holds the op name.

- `io_info` loads the model (into the cache) and returns a JSON manifest, so a
  client can pack tensors without hard-coding names, order, dtypes or sizes:

  ```json
  {"schema_version": 1, "model": "/models/llama_p128_l0_together.axmodel", "cached": true,
   "inputs": [{"name": "K_cache", "dtype": 10, "dtype_name": "FLOAT16", "axcl_dtype": 0,
               "shape": [1, 255, 192], "bytes": 97920}],
   "outputs": [{"name": "output", "dtype": 10, "dtype_name": "FLOAT16", "axcl_dtype": 0,
                "shape": [1, 1, 576], "bytes": 1152}]}
  ```

  Entries are in engine order. `dtype` is the ONNX `TensorProto.DataType` a
  request must use for that input and the one an output comes back with,
  from the same engine-to-ONNX mapping the run path checks against;
  `axcl_dtype` is the engine's own code. An engine type with no ONNX
  counterpart is reported as `"dtype": 0, "dtype_name": "UNSUPPORTED"` and
  such a model cannot be run. `llm_build` layers report their bf16 K/V/hidden
  tensors with engine type 0, which the worker reads as FLOAT16, and `mask` as
  BFLOAT16; the payload is the same 16-bit pattern either way.
- `unload` drops one model from the cache and answers
  `{"schema_version": 1, "unloaded": 1, "loaded": 3}`; with neither an
  artifact ID nor a path it drops every model. Unloading a model that is not
  loaded is not an error (`"unloaded": 0`).
- `run` runs the model at the path in `model`. It is the path-as-op request
  form for paths longer than the op field's 128 bytes.

### Resident inputs: `run_resident` and `reset_state`

A cached model's device buffers stay allocated between requests, so an input
can simply stay where it is. That is what an LLM decode loop wants for a
layer's KV cache: each call changes one row of a `[1, cache_len, kv_dim]`
tensor, and the original request form uploads the whole of it every time.
`run_resident` expresses three things per request, without changing the v5
wire format:

| | how it is said |
| --- | --- |
| input `i` stays as it is on the card, nothing is sent for it | the tensor for input `i` has no elements (shape `[0]`), under the input's dtype |
| after execution, output `j` is copied into input `i` at byte offset `slot` x (byte size of output `j`) | control line `write j i slot` |
| output `j` is not returned | control line `omit j`; it comes back as a tensor with no elements |

The model is named as for `run` (artifact ID, or a path in the `model` bytes).
The control is UTF-8 text in the request's `artifact` bytes, one directive per
line, at most 4096 bytes:

```
state 1791538852693001
write 0 0 17
write 1 1 17
omit 0
omit 1
```

`state <id>` names the resident state the request continues. The response's
manifest is `{"schema_version": 1, "state_id": <id>}`.

- `reset_state` (same naming of the model) loads the model if needed,
  zero-fills every input buffer on the card and returns a new state id: the
  start of a conversation, with nothing uploaded.
- `run_resident` without a `state` line establishes a state from the request:
  every input has to be sent in full, and the response carries the new id.
- `run_resident` with `state <id>` uploads the inputs that are sent, keeps the
  empty ones, and answers with the same id.
- A `write` needs an output and an input of the same engine dtype, the
  input's size a multiple of the output's, and `slot` inside it. The copy
  happens after execution and before the outputs are downloaded, so a row can
  be both written and returned.
- The whole request is checked before anything is uploaded: a refused request
  (count, dtype, size, a bad directive) leaves the state as it was.

**Lost state.** The state belongs to the cache entry. It ends when the entry
does (eviction by `--max-loaded` or by a failed load's retry, a changed or
missing file, `unload`, a device failure, a worker restart), when the model
is run through any of the original request forms (which overwrite every
input), and when another `reset_state` or stateless `run_resident` replaces
it. A request whose `state` is not the entry's current one, or that sends an
empty input without a `state`, is refused with an error that starts with
`resident state lost` and never runs on whatever the buffers hold; the client
then sends every input in full. State ids start from the clock at worker
start, so an id from before a restart cannot match. With `--no-cache` no
model stays loaded: both ops are refused with the same error, and the
capabilities say `"resident_state": false`.

**Two clients.** There is one state per model entry and the worker serves one
request at a time. Two clients that use different models do not interact. Two
clients that use the same model each invalidate the other's state when they
reset or re-establish it: each then gets `resident state lost` and uploads
again. They never read each other's cache, but they make no progress faster
than the full-upload form, so give each conversation its own copy of the
model files (the cache key is the path).

**Where the row copy runs.** By default (`--row-copy device`) it is one
`axclrtMemcpy(input + offset, output, row, AXCL_MEMCPY_DEVICE_TO_DEVICE)` per
`write`: the row never comes to the worker's memory. The whole-buffer form of
that call is what `scripts/axera/vm/axcl_batch_runner.c` and the resident
training runners use on the card; a destination that points *into* a device
buffer has not been run on a card yet (see "what was checked" below).
`--row-copy host` avoids it: the worker keeps its own copy of each input,
downloads the row, patches the copy and uploads the whole input again. That
uses whole-buffer copies only and still saves the network transfer, but not
the upload from the worker to the card.

**Why this form.** The Hexagon worker already keeps recurrent state on the
device, and its idiom is reused where it fits: an input sent empty means "the
value the device holds", and the output that is left on the device comes back
empty. Its state pairs are fixed by the compiled program (`program.txt`), with
the whole output looped into the whole input, so nothing else needs saying.
Here the request has to name an output, an input and a slot, and has to say
which state it believes the worker holds, so those travel as a small explicit
control. It is text rather than JSON because the worker has no JSON parser,
and it rides in `artifact` because that field is otherwise unused by a run
that names a model already on the worker. Old clients never send
`run_resident` and old request forms are answered exactly as before (the only
change they see is internal: inputs are now all checked before the first is
uploaded).

With `Detailed` profiling a `run_resident` request adds an `axcl_row_copy`
event between `axcl_execute` and `axcl_download`.

`tools/onnx-remote/python/onnx_remote_client.py` is a numpy-only Python client
for the wire protocol (`Client.run`, `run_path`, `io_info`, `unload`,
`load_compiled`, `run_compiled`, `capabilities`, `reset_state`,
`run_resident` with `keep(dtype)` for an input that is not sent); it works
against every worker here.

`remote_axcl_worker.cpp` can be syntax-checked without the SDK against the
declarations in `test/axcl_stub/axcl.h` (the command is in that header). The
stub has no definitions and is not on the real build's include path.

What was checked for `run_resident` / `reset_state`, and what was not: the
worker compiles with `-Wall -Wextra` against the stub and against the AXCL
SDK's own headers (syntax only). Linked against a scratch fake AXCL (host
memory as device memory, outputs a hash of all input bytes), it was driven by
the Python client: 36 resident calls on three models with SmolLM2-135M's layer
shapes matched the full-upload form bit for bit in both `--row-copy` modes,
and every lost-state case above was produced (eviction, changed file,
`unload`, old-form run, another client's reset, `--no-cache`). It has **not**
been built against the real runtime or run on a card.

### `run_plan`: a chain of executions with device buffers that persist

`run_plan` runs a whole plan in one request: model executions, device buffers,
device-to-device copies and host transfers, the card-side counterpart of the
axcl runner's `PLAN` (one decode step of a Pulsar-free model, where every
tensor between programs stays on the card). The request's `artifact` bytes hold
the control, one directive per line:

```text
session <id>                          continue this session (first line; without it a new one)
model <mid> <path>                    load <path> as model <mid>, owned by the session
buffer <bid> <bytes>                  allocate device buffer <bid>, zero-filled
bind <mid> I|O <idx> <bid> <offset>   point model input/output <idx> at buffer+offset
exec <mid>                            execute model <mid>
copy <dbid> <doff> <sbid> <soff> <n>  device-to-device copy
write <bid> <offset> <n> <k>          upload request input <k> (n bytes) into buffer+offset
read <bid> <offset> <n>               append n bytes of buffer+offset to the outputs (UINT8)
free                                  release the session
```

The response's `artifact_id` is the session id. A session keeps its models and
buffers between requests, so a decode loop can rewrite one input and execute
again without re-uploading the rest. Session models are not in the LRU cache,
so nothing evicts them mid-plan. A failing directive stops the plan with its
line number, and the session keeps what already ran. The Python client has
`run_plan(control, inputs, session=..., profiling=...)`.

What was checked: the worker compiles with `-Wall -Wextra` against the AXCL
SDK's headers. It was built in the card VM and run on the card
(`tools/onnx-remote/test/axcl_run_plan_check.py`): a plan with two chained
executions of a 2560x2560 linear matched two host round trips bit for bit, a
second plan on the same session matched too, and a bad directive was refused
with its line number. The split-K down projection of the Pulsar-free PLaMo
decode also ran as one plan
(`tools/onnx-remote/test/axcl_run_plan_split_check.py`): a 4x2560 input is
copied on the card into four slices, four linears run, and a two-input Add
sums the partials, with a result equal to the one-program-at-a-time chain.
The same split was also run with PLaMo layer 0's real `down_proj` (the four
K-slices emitted into the template with their weight tables, and three Adds
with grids calibrated on the real partial sums): the device chain equals the
host chain exactly and is 0.86% from the float reference, the error of the
linears themselves
(`tools/onnx-remote/test/axcl_run_plan_split_check.py`, with `ONNX_REMOTE_PARTIAL`
taking `{}` for the part and `ONNX_REMOTE_INPUT` / `ONNX_REMOTE_REF` set). A
two-output model (`tools/onnx-remote/test/axcl_run_plan_multi_out_check.py`)
binds and reads both outputs, equal to the host run and to numpy within 4e-5.
PLaMo layer 0's MLP block runs as two plans
(`tools/onnx-remote/test/axcl_run_plan_mlp_block_check.py`): the pre-MLP RMS
(retargeted to real activations), the gate and up linears with their real
weights, silu, and the split down projection. The two unit RMS norms between
them run on the host, because the Pulsar-free `crms10240` template clips its
output grid and its retarget is refused. Against the float reference the gate
and up linears are 1.2% and 1.5%, the silu 0.05%, the product 0.27%, and the
block output 0.86%; the check asserts limits about twice those.
Not yet covered: a full PLaMo decoder layer (attention, RoPE and the post-MLP
norm templates are not built yet), and device-side unit norms.

