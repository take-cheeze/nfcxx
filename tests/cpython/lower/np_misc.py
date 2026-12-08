import numpy as np

a = np.array([3, 1, 2, 5, 4])
b = np.sort(a)
idx = np.argsort(a)
c = np.concatenate([a, b])
d = np.stack([a, b])
e = np.array([[1.5, 2.25], [1e-5, 3.0]])
f = np.array([True, False, True])
g = np.array([1e10, 1.0])
h = np.zeros(1500)
t = 0
for v in a:
    t += v
result = (b, idx, c, d, d.T.shape, e, f, f.sum(), g, h, t, np.unique(np.array([3, 1, 3, 2, 1])), a.tolist(),
          float(a[0]), int(e[0, 0]), a.astype(float), np.array(2.5) * 2, np.float64(1.0) / 3, np.int64(7) // 2, len(d),
          list(a), np.full((2, 2), 7), np.prod(a), a.mean(), np.median(a), np.array([[1, 2], [3, 4]]) == 2)
