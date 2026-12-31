# The vision front end in Ruby

A port of `scripts/vision_*.py` (ffmpeg filters as ONNX, `docs/notes/vision-onnx.md`) to `scripts/uopgen/vision/`, next to the
ONNX reader and the C generators it feeds (`docs/notes/uop-host-image.md`). It runs without Python; the Python stays, and is the
oracle of the port's test until everything is over.

    scripts/uopgen/vision/cli.rb -o OUT.onnx|OUT.c|OUT.so [--size WxH] 'ffmpeg -s 1920x1080 -pix_fmt yuv420p -i in.yuv -vf hflip out.yuv'
    ruby tests/lean-pathb/vision/ruby_parity.rb [--build]

The test gives each command to both: both must refuse it, or make the same model to the byte and the same C. It needs python3
with onnx and NumPy, and the compiler of `lean/Vision` (`VISION_ONNX=PATH`, or `cd lean && lake build vision_onnx`), which the
Ruby side runs too.

## Ported

| Ruby (`scripts/uopgen/vision/`) | Python | what |
|---|---|---|
| `onnx.rb` | `onnx.helper`, protobuf | nodes, tensors, models as the structs of `UopGen::OnnxModel`, and their bytes |
| `ints.rb` | `vision_ints.py` | all of it |
| `nodes.rb` | `vision_onnx.py` | custom nodes, the compiler's answers, `lower` |
| `text.rb` | `vision_ffmpeg_text.py` | all of it |
| `frame.rb`, `graph.rb`, `model.rb` | `vision_ffmpeg.py` | `Frame`, the filter graph, the command line, `frame_model` |
| `filters/basic.rb` | `vision_ffmpeg.py` | `negate lut lutyuv lutrgb limiter hflip vflip transpose crop convolution null copy pixdesctest realtime cue` |
| `filters/tables.rb`, `window.rb`, `multi.rb` | `vision_ffmpeg_filters.py`, `vision_filters.py` | `eq boxblur avgblur unsharp median split hstack vstack` |
| `filters/counts.rb`, `scope.rb`, `measure.rb`, `reports.rb` | `vision_ffmpeg_measure.py`, `_counts.py`, `vision_filters_measure.py`, `_counts.py`, `_scope.py` | measures, counts, scopes and what the measures print (`ruby_parity_measure.rb`) |
| `filters/denoise.rb`, `freq.rb`, `spatial.rb` | `vision_ffmpeg_denoise.py`, `_freq.py`, `_spatial.py`, their `vision_filters_*` | `hqdn3d bitplanenoise pp7 removelogo nlmeans vaguedenoiser dctdnoiz owdenoise fftdnoiz fftfilt convolve xcorrelate deblock bilateral dblur` (`smartblur sab` wait for scale) |
| `host.rb`, `load.rb` | `vision_host.py` | render and compile; `load` through Fiddle |
| `run.rb`, `view.rb`, `probe.rb` | `vision_run.py`, `vision_ffmpeg.py`, `vision_filters_content.py` | the runner, the frames a run takes, `mpdecimate decimate thumbnail`, `probe` |
| `define.rb`, `cv.rb` | `vision_onnx.py`, `vision_cv.py` | `define`, `--custom`, `--lower`; OpenCV's functions (`UopGen::Vision::OpenCV`) |

`tests/lean-pathb/vision/ruby_run.py` runs the commands of `video.py` through both runners and ffmpeg (the two runners' files
must be the same bytes), and compares the models of `define.rb` and `cv.rb` with Python's.

Not ported, and refused by name where a command asks: `scale` and a `format` that converts, sources, float frames,
`mergeplanes`.

## Conventions

- **Same names, same order.** A function of Python is a method of the same name, and it makes its nodes and initializers in the
  same order: names are numbered as they are made, so the test sees any difference. `dict` order is `Hash` order.
- **Filters** go in `filters/*.rb` (picked up by being there): `filter(name, formats, order) { |frames, options| }` in
  `UopGen::Vision::FFmpeg`, `one { |f, o| }` for one input; `basic(name) { |f, args, like| }` for one that reads its own text.
  A filter that returns several frames in time returns `Results`.
- **Operators on planes** (`WRITTEN`): `Nodes.written(name, attrs) { |g, planes, a| [planes] }`, `a` keyed by String.
- **NumPy** becomes Arrays: an image of numbers `[H, W]` is an Array of rows; `const` takes nested Arrays, or flat ones with `dims:`.
- **Numbers.** `Vision.f32(x)` for `np.float32(x)`; `round(half: :even)` for Python's `round`; `to_i` for `int()`; `div` and
  `Integer#/` floor as `//` does. An operation where Python's `math` raises must raise here too (`Text.pow`, `Text.domain`):
  Ruby answers infinity or a complex number instead.
- **Errors.** `ValueError` is `UopGen::Vision::Error`, `OverflowError` is `RangeLeft`. The messages need not be the same.
- `number - real` is `real.rsub(number)`; `number * real` works.
- Attributes that are floats are rounded to float32 by `custom_node`, as protobuf did.

## What is left, by module

Each line can be done by itself, in new files; only the first is needed by others.

| part | Python | needs |
|---|---|---|
| scale, resize | `vision_swscale.py`, `vision_resize.py`, `_scale` and `Frame.scale` of `vision_ffmpeg.py` | |
| colours and tables | the rest of those in `vision_ffmpeg_filters.py` and `vision_filters.py` (`curves colorlevels hue colorbalance` ...) | |
| places and several inputs | `pad overlay blend xstack lut2 masked* draw*` ... of the same two files; `pads` of `mergeplanes` | |
| over time | `vision_ffmpeg_time.py`, `vision_filters_time.py`, `vision_filters_content.py` | |
| warps | `vision_ffmpeg_warp.py`, `vision_filters_warp.py`, `_geq.py`, `_360.py` | |
| noise | `smartblur sab` (`blurred` of `vision_swscale.py`) | scale |
| keys, transitions | `vision_ffmpeg_key.py`, `vision_filters_key.py`, `_xfade.py` | |
| sources and floats | `vision_ffmpeg_sources.py`, `_moving.py`, `_float.py`; `_source` in `graph.rb`, `host_float.rb` in `host.rb` | |
| tests | `tests/lean-pathb/vision/{front,frames,video}.py` | running |
