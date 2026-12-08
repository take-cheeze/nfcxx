import numpy as np


def normalize(v):
    n = np.linalg.norm(v)
    if n == 0:
        return v
    return v / n


def power_iteration(m, steps):
    v = np.ones(m.shape[0])
    for _ in range(steps):
        v = normalize(m @ v)
    return v @ m @ v


def mandel_count(cx, cy, limit):
    zx = 0.0
    zy = 0.0
    i = 0
    while i < limit and zx * zx + zy * zy <= 4.0:
        zx, zy = zx * zx - zy * zy + cx, 2 * zx * zy + cy
        i += 1
    return i


m = np.array([[2.0, 1.0], [1.0, 3.0]])
grid = np.zeros((4, 6), dtype=int)
for r in range(4):
    for c in range(6):
        grid[r, c] = mandel_count(-2.0 + c * 0.5, -1.0 + r * 0.6, 20)
acc = []
for row in grid:
    acc.append(int(row.sum()))
w = np.linspace(-1, 1, 7)
result = (normalize(np.array([3.0, 4.0])), power_iteration(m, 50), grid, acc, w[w > 0].sum(),
          np.mean(grid, axis=1), np.sum(grid, axis=0, keepdims=True), np.transpose(grid).shape)
