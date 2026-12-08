import numpy as np

x = np.linspace(0.0, 1.0, 5)
y = np.sqrt(x) + np.sin(x) * np.cos(x) - np.exp(-x)
z = np.zeros((2, 3)) + np.ones(3)
result = (x, y, z, np.abs(np.array([-1.5, 2.0, -0.0])), np.floor(x * 3), np.round(y, 3), np.log(np.array([1.0, np.e, 10.0])),
          np.maximum(x, 0.5), np.minimum(np.arange(5), 2), np.pi, np.clip(np.arange(6), 1, 4), np.cumsum(np.arange(5)),
          np.var(y), np.std(y), np.dot(x, x), np.argmax(y), np.argmin(y))
