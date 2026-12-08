import numpy as np

a = np.array([1, 2, 3, 4, 5, 6])
b = a.reshape(2, 3)
c = b * 2.5 + 1
d = np.arange(12).reshape((3, 4))
result = (a, b, c, d.T, d.shape, d.ndim, d.size, d.dtype, c.dtype, a.sum(), c.mean(), d.sum(axis=0), d.max(axis=1),
          d[1], d[1, 2], d[:, 1], d[::2, ::-1], -a, a ** 2, a / 2, a // 4, a % 4)
