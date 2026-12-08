import numpy as np

a = np.arange(6).reshape(2, 3)
rows = [r.sum() for r in a]
stats = {name: float(fn(a)) for name, fn in [("mean", np.mean), ("std", np.std), ("max", np.max)]}
lines = [f"{v:6.3f}" for v in np.linspace(0, 1, 4)]
labels = [f"row{i}: {list(r)}" for i, r in enumerate(a)]
result = (rows, stats, lines, labels, 4 in a, 10 in a, f"{np.float64(2.5):.2f}", f"{np.int64(7):03d}", f"{a}",
          "%.2f" % np.pi, a[a > 2].tolist())
