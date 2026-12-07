import numpy as np

a = np.arange(20).reshape(4, 5)
a[0] = 7
a[1, 1:3] = -1
a[:, 4] += 100
mask = a % 2 == 0
b = a[mask]
a[a > 50] = 0
c = a[np.array([0, 2])]
s = a[1:3]
s[0, 0] = 99
result = (a, b, c, s, mask.sum(), a[..., 0], a[None, 0].shape, a[-1, -1], (a > 5).any(), (a >= -1).all(), a.flatten(),
          np.where(a > 10, a, -a))
