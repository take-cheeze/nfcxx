// The functions of passes_bad.cpp without their errors.
#include <vector>
void step(int);

int arms(int n) {
	const int *p = &n;
	int inner = n;
	if (n > 3) {
		p = &inner;
	} else if (n > 1) {
		int other = 2;
		const int *q;
		int kept = other;
		{
			q = &kept;
		}
		step(*q);
	} else {
		int set = 1;
		step(set);
	}
	return *p;
}

int nested(int n) {
	std::vector<int> v(1);
	int sum = 0;
	for (int i = 0; i < n; i++) {
		for (int j = 0; j < i; j++) v.push_back(j);
		int &first = v[0];
		sum += first;
	}
	return sum;
}

int handled(int n) {
	int sum = 0;
	int round = 0;
	const int *p = &sum;
	for (int i = 0; i < n; i++) {
		try {
			for (int j = 0; j < i; j++) {
				round = j;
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

void step(int) {}
int main() { return arms(5) + arms(2) + arms(0) + nested(4) + handled(4) == 0; }
