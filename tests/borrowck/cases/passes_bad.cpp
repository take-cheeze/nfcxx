// What the passes of the checker over a function must find whatever its shape: one pass where it has no loop, and the loops solved from the
// inside out where it has. The errors come in this order (tests/borrowck/run.sh).
// ERROR: _Z4armsi use-after-scope 24
// ERROR: _Z4armsi uninitialized 27
// ERROR: _Z4armsi use-after-scope 29
// ERROR: _Z6nestedi loan-conflict 38
// ERROR: _Z7handledi use-after-scope 58
#include <vector>
void step(int);

// No loop: errors in several arms, and one after they meet.
int arms(int n) {
	const int *p = &n;
	if (n > 3) {
		int inner = n;
		p = &inner;
	} else if (n > 1) {
		int other = 2;
		const int *q;
		{
			int gone = other;
			q = &gone;
		}
		step(*q);
	} else {
		int unset;
		step(unset);
	}
	return *p;
}

// The element is taken in the outer loop and used after the inner one, which may move it.
int nested(int n) {
	std::vector<int> v(1);
	int sum = 0;
	for (int i = 0; i < n; i++) {
		int &first = v[0];
		for (int j = 0; j < i; j++) v.push_back(j);
		sum += first;
	}
	return sum;
}

// The handler goes on with the outer loop.
int handled(int n) {
	int sum = 0;
	const int *p = &sum;
	for (int i = 0; i < n; i++) {
		try {
			for (int j = 0; j < i; j++) {
				int round = j;
				p = &round;
				step(j);
			}
		} catch (int) {
			continue;
		}
		sum += *p;
	}
	return sum;
}
