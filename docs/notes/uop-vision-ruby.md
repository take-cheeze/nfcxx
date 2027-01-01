# The vision front end in Ruby

`scripts/uopgen/vision/` turns ffmpeg filters and OpenCV calls into ONNX (`docs/notes/vision-onnx.md`), next to the ONNX reader
and the C generators it feeds (`docs/notes/uop-host-image.md`). It runs without Python. It was ported from a Python front end,
which has since been removed.

    ruby scripts/uopgen/vision/cli.rb -o OUT.onnx|OUT.c|OUT.so [--size WxH] 'ffmpeg -s 1920x1080 -pix_fmt yuv420p -i in.yuv -vf hflip out.yuv'
    ruby scripts/uopgen/vision/run.rb -v 'ffmpeg -i in.mp4 -vf unsharp out.mp4'

It runs the compiler of `lean/Vision` (`VISION_ONNX=PATH`, or `cd lean && lake build vision_onnx`).

## Files

| `scripts/uopgen/vision/` | what |
|---|---|
| `onnx.rb` | nodes, tensors, models as the structs of `UopGen::OnnxModel`, and their bytes |
| `ints.rb` | exact integer arithmetic as ONNX operators |
| `nodes.rb` | custom nodes, the compiler's answers, `lower` |
| `text.rb` | the text of ffmpeg's filter graphs |
| `frame.rb`, `graph.rb`, `model.rb` | `Frame`, the filter graph, the command line, `frame_model` |
| `filters/basic.rb` | `negate lut lutyuv lutrgb limiter hflip vflip transpose crop convolution null copy pixdesctest realtime cue` |
| `filters/tables.rb`, `window.rb`, `multi.rb` | `eq boxblur avgblur unsharp median split hstack vstack` |
| `filters/counts.rb`, `scope.rb`, `measure.rb`, `reports.rb` | counts, scopes, measures and what the measures print |
| `filters/denoise.rb`, `freq.rb`, `spatial.rb` | `hqdn3d bitplanenoise pp7 removelogo nlmeans vaguedenoiser dctdnoiz owdenoise fftdnoiz fftfilt convolve xcorrelate deblock bilateral dblur` |
| `host.rb`, `load.rb` | render and compile the C; `load` through Fiddle |
| `run.rb`, `view.rb`, `probe.rb` | the runner, the frames a run takes (`mpdecimate decimate thumbnail`), `probe` |
| `define.rb`, `cv.rb` | `define`, `--custom`, `--lower`; OpenCV's functions (`UopGen::Vision::OpenCV`) |

The files of `filters/` that the table does not name hold the rest, one or two for each group: scaling and formats, sources,
floats, colours, places, several inputs, time, warps, keys and `xfade`.

## Conventions

- **Order.** Names of nodes and initializers are numbered as they are made, and `Hash` order is kept.
- **Filters** go in `filters/*.rb` (picked up by being there): `filter(name, formats, order) { |frames, options| }` in
  `UopGen::Vision::FFmpeg`, `one { |f, o| }` for one input; `basic(name) { |f, args, like| }` for one that reads its own text.
  A filter that returns several frames in time returns `Results`.
- **Operators on planes** (`WRITTEN`): `Nodes.written(name, attrs) { |g, planes, a| [planes] }`, `a` keyed by String.
- **Images of numbers** `[H, W]` are an Array of rows; `const` takes nested Arrays, or flat ones with `dims:`.
- **Numbers.** `Vision.f32(x)` rounds to float32, `round(half: :even)` rounds as ffmpeg's `lrint` does, `to_i` cuts off, `div` and
  `Integer#/` floor. What has no value (`Text.pow`, `Text.domain`) raises: Ruby would answer infinity or a complex number.
- **Errors.** A command that is refused raises `UopGen::Vision::Error`, a value that does not fit its type `RangeLeft`.
- `number - real` is `real.rsub(number)`; `number * real` works.
- Attributes that are floats are rounded to float32 by `custom_node`.

## Tests

`tests/lean-pathb/vision/run.sh` runs `check.rb`, `front.rb`, `custom.rb`, `video.rb`, `frames.rb` and `gst.rb` against ffmpeg,
OpenCV and ONNX Runtime. Ruby has no bindings of the last two, so `peer.rb` talks to them through a Python process (`peer.py`),
which holds no code of the front end.
