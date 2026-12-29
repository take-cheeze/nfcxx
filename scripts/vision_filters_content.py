"""mpdecimate, decimate and thumbnail of ffmpeg 6.1.1: which frames of a video they keep, by what is in them.

Each is a generator of the numbers of the frames that are kept, in their order. `video` gives them the frames: video.there(j) says
whether there is a frame j, video.planes(j) are its planes as arrays (one of three dimensions for a packed format), and
video.done(j) says that the frame is not kept and not asked for again. vision_ffmpeg.view_of runs them.
"""
import numpy as np

# the names of the operations of Frame.reorder that these are
NAMES = ("mpdecimate", "decimate", "thumbnail")


def _mpdecimate(video, args):
    """vf_mpdecimate.c: a frame goes if no 8x8 block of no plane differs much from the last frame that stayed."""
    hi, lo, most, keep = (int(v) for v in args[:4])
    frac = np.float32(args[4])

    def differs(a, b):
        h, w = a.shape
        if h < 8 or w < 16:
            return False
        # blocks every 4 pixels, from the column 8 on
        d = np.abs(a.astype(np.int32) - b)
        s = np.zeros((h + 1, w + 1), np.int64)
        s[1:, 1:] = d.cumsum(0).cumsum(1)
        y, x = np.arange(0, h - 7, 4)[:, None], np.arange(8, w - 7, 4)[None, :]
        sad = s[y + 8, x + 8] - s[y, x + 8] - s[y + 8, x] + s[y, x]
        most_over = int(np.float32((w // 16) * (h // 16)) * frac)
        return bool((sad > hi).any() or np.count_nonzero(sad > lo) > most_over)

    ref, dropped, kept, j = None, 0, 0, 0
    while video.there(j):
        cur = video.planes(j)
        drop = False
        if ref is not None:
            if keep > 0 and -1 < kept < keep:
                kept += 1
            elif not (most > 0 and dropped >= most or most < 0 and dropped - 1 > most):
                drop = not any(differs(a, b) for a, b in zip(cur, ref))
        if drop:
            dropped, kept = max(1, dropped + 1), -1
            video.done(j)
        else:
            ref = [p.copy() for p in cur]
            dropped, kept = min(-1, dropped - 1), max(kept, 0)
            yield j
        j += 1


def _decimate(video, args):
    """vf_decimate.c: of every `cycle` frames the one goes that differs least from the frame before it, or the one behind the
    last change of scene. A rest of fewer frames stays."""
    cycle, bx, by, chroma, sw, sh = (int(v) for v in (args[0], *args[3:]))
    dup, sc = float(args[1]), float(args[2])

    def metrics(a, b):
        h, w = a[0].shape
        nx, ny = (w + bx // 2 - 1) // (bx // 2), (h + by // 2 - 1) // (by // 2)
        diffs = np.zeros((ny, nx), np.int64)
        for p in range(3 if chroma and len(a) > 2 else 1):
            d = np.abs(a[p].astype(np.int64) - b[p])
            hx, hy = (bx // 2 >> (sw if p else 0)), (by // 2 >> (sh if p else 0))
            sums = np.add.reduceat(np.add.reduceat(d, np.arange(0, d.shape[0], hy), 0), np.arange(0, d.shape[1], hx), 1)
            diffs[:sums.shape[0], :sums.shape[1]] += sums
        four = diffs[:-1, :-1] + diffs[:-1, 1:] + diffs[1:, :-1] + diffs[1:, 1:]
        return int(four.max()) if four.size else -1, int(diffs.sum())

    last, j = None, 0
    while True:
        queue = []
        while len(queue) < cycle and video.there(j):
            cur = video.planes(j)
            queue.append((j, *((2 ** 63 - 1,) * 2 if last is None else metrics(last, cur))))
            last = [p.copy() for p in cur]
            j += 1
        if len(queue) < cycle:
            yield from (q[0] for q in queue)
            return
        h, w = last[0].shape
        scene, double = int(255 * w * h * sc / 100), int(255 * bx * by * dup / 100)
        change, lowest = -1, 0
        for i, (_, most, total) in enumerate(queue):
            if total > scene:
                change = i
            if most < queue[lowest][1]:
                lowest = i
        drop = change if change >= 0 and not queue[lowest][1] < double else lowest
        for i, q in enumerate(queue):
            if i == drop:
                video.done(q[0])
            else:
                yield q[0]


def _thumbnail(video, args):
    """vf_thumbnail.c: of every n frames the one whose histogram is closest to their mean one, in double, and of a rest too."""
    n, offset = int(args[0]), int(args[1])  # offset: of the first of three bytes in a packed pixel

    def histogram(j):
        planes = video.planes(j)
        if planes[0].ndim == 3:
            planes = [planes[0][:, :, offset + c] for c in range(3)]
        return np.concatenate([np.bincount(p.ravel(), minlength=256) for p in planes[:3]])

    j = 0
    while video.there(j):
        batch = []
        while len(batch) < n and video.there(j):
            batch.append((j, histogram(j)))
            j += 1
        every = np.array([h for _, h in batch])
        mean = every.sum(0).astype(np.float64) / len(batch)
        errors = mean - every.astype(np.float64)
        errors = np.cumsum(errors * errors, axis=1)[:, -1]  # cumsum adds in order, as the C loop does
        best = batch[int(np.argmin(errors))][0]  # the first of the least
        for k, _ in batch:
            if k != best:
                video.done(k)
        yield best


def chosen(name, video, args):
    return {"mpdecimate": _mpdecimate, "decimate": _decimate, "thumbnail": _thumbnail}[name](video, args)
