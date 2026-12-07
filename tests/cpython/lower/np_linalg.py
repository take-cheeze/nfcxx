import numpy as np
import numpy.linalg as la
from numpy import linalg

m = np.array([[4.0, -2.0, 1.0], [3.0, 6.0, -4.0], [2.0, 1.0, 8.0]])
v = np.array([12.0, -25.0, 32.0])
x = np.linalg.solve(m, v)
result = (m @ m, m @ v, x, np.allclose(m @ x, v), la.det(m), la.inv(m), np.linalg.norm(v), linalg.det(np.eye(2) * 3), m.T @ np.eye(3),
          np.matmul(np.arange(6).reshape(2, 3), np.arange(6).reshape(3, 2)))
