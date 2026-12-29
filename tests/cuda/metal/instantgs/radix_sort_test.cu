// radix_sort.cu against std::stable_sort, through both of radix_sort.h's ways in: sortKeys, and record with a launch graph
#include "common/radix_sort.h"
#include "common/launch_graph.h"
#include <algorithm>
#include <cstdio>
#include <random>
#include <vector>

int main()
{
	using radix_sort::KeyT;
	std::mt19937_64 rng(1);
	const struct { unsigned int n, cap; int begin, end; } cases[] = {
		{1, 1, 0, 8}, {1000, 5000, 32, 64}, {4095, 4096, 0, 64}, {4096, 4096, 24, 64}, {4097, 9000, 32, 45},
		{100000, 131072, 32, 64}, {100000, 131072, 24, 64}, {0, 4096, 32, 64}, {1u << 20, 1u << 20, 0, 40}};
	int wrong = 0;
	for (const auto& c : cases)
		for (int recorded = 0; recorded < 2; ++recorded)
		{
			// few different digits in the low part, so that the order of equal keys shows
			std::vector<KeyT> in(c.cap), want, got(c.n);
			for (unsigned int i = 0; i < c.cap; ++i)
				in[i] = (rng() & 0x0303030303030000ull) << 2 | (KeyT)(i & 0xffff) | (rng() & 0xff00000000000000ull);
			want.assign(in.begin(), in.begin() + c.n);
			const KeyT mask = c.end - c.begin >= 64 ? ~0ull : (1ull << (c.end - c.begin)) - 1;
			std::stable_sort(want.begin(), want.end(),
				[&](KeyT a, KeyT b) { return ((a >> c.begin) & mask) < ((b >> c.begin) & mask); });
			const int passes = radix_sort::passes(c.begin, c.end);
			KeyT *d_in, *d_out, *d_spare;
			unsigned int* d_count;
			void* d_temp;
			cudaMalloc(&d_in, c.cap * sizeof(KeyT)); cudaMalloc(&d_out, c.cap * sizeof(KeyT));
			cudaMalloc(&d_spare, c.cap * sizeof(KeyT)); cudaMalloc(&d_count, 4);
			cudaMalloc(&d_temp, radix_sort::tempBytes(c.cap, passes));
			cudaMemcpy(d_in, in.data(), c.cap * sizeof(KeyT), cudaMemcpyHostToDevice);
			cudaMemcpy(d_count, &c.n, 4, cudaMemcpyHostToDevice);
			if (recorded)
			{
				launch_graph::List list;
				launch_graph::Graph graph;
				radix_sort::record(list, radix_sort::bindScratch(d_temp, c.cap, c.begin, c.end), d_in, d_out, d_spare, c.cap,
					d_count, c.begin, c.end);
				if (graph.launch(list, 0) != cudaSuccess)
					++wrong;
			}
			else
				radix_sort::sortKeys(d_temp, radix_sort::Scratch::Fresh, d_in, d_out, d_spare, c.cap, d_count, c.begin, c.end, 0);
			if (c.n)
				cudaMemcpy(got.data(), d_out, c.n * sizeof(KeyT), cudaMemcpyDeviceToHost);
			const bool ok = got == want && cudaGetLastError() == cudaSuccess;
			if (!ok)
			{
				std::printf("FAIL sort of %u keys, bits %d..%d%s\n", c.n, c.begin, c.end, recorded ? ", recorded" : "");
				++wrong;
			}
			cudaFree(d_in); cudaFree(d_out); cudaFree(d_spare); cudaFree(d_count); cudaFree(d_temp);
		}
	std::printf("%s radix sort: %d of %zu wrong\n", wrong ? "FAIL" : "ok  ", wrong, 2 * sizeof cases / sizeof cases[0]);
	return wrong != 0;
}
