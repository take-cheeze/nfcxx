// binning.cu's bucket offsets as port.patch has them (a launch of totals in place of the lookback), against a sum on the CPU,
// through CudaRasterizer::recordBucketOffsets
#include "rasterizer/buffers.h"
#include "common/launch_graph.h"
#include <cstdio>
#include <random>
#include <vector>

int main()
{
	std::mt19937 rng(1);
	int wrong = 0;
	const int sizes[] = {1, 1023, 1024, 1025, 5000, 40000};
	for (const int T : sizes)
	{
		std::vector<uint2> ranges(T);
		unsigned int pairs = 0;
		for (int i = 0; i < T; ++i)
		{
			const unsigned int n = rng() % 8 == 0 ? rng() % 3000 : rng() % 40;
			ranges[i] = make_uint2(pairs, pairs + n);
			pairs += n;
		}
		const unsigned int cap = 1u << 16;
		const ImageTileSplitRule rule = {nullptr, pairs, 512, 4, 1.5f, pairs / 2 + 1, pairs * 2 + 2};
		const ImageTileSplitPlan image = imageTileSplitPlan(pairs, rule);
		CudaRasterizer::ImageState state{};
		TileSplitPlan split{};
		BucketStatusTail tail{};
		const unsigned int words = bucketScanStatusWords(T);
		cudaMalloc(&state.ranges, T * sizeof(uint2));
		cudaMalloc(&state.bucket_offsets, T * 4);
		cudaMalloc(&state.bucket_scan_status, words * 4);
		cudaMalloc(&split.tile_split_first, T * 4);
		cudaMalloc(&split.tile_split_list, cap * 4);
		cudaMalloc(&split.tile_split_local_T_ready, cap * 4);
		cudaMalloc(&split.tile_split_color_ready, cap * 4);
		split.cap = cap;
		BucketStatusTail* const d_tail = bucketStatusTail(state.bucket_scan_status, T);
		split.tile_split_count = &d_tail->tile_split_count;
		split.image_plan = &d_tail->image_plan;
		cudaMemcpy(state.ranges, ranges.data(), T * sizeof(uint2), cudaMemcpyHostToDevice);
		cudaMemset(state.bucket_scan_status, 0, words * 4);
		launch_graph::List list;
		launch_graph::Graph graph;
		CudaRasterizer::recordBucketOffsets(list, T, state, rule, split, true);
		if (graph.launch(list, 0) != cudaSuccess)
			++wrong;
		std::vector<uint32_t> got(T), first(T);
		cudaMemcpy(got.data(), state.bucket_offsets, T * 4, cudaMemcpyDeviceToHost);
		cudaMemcpy(first.data(), split.tile_split_first, T * 4, cudaMemcpyDeviceToHost);
		cudaMemcpy(&tail, d_tail, sizeof tail, cudaMemcpyDeviceToHost);
		uint32_t sum = 0, splits = 0;
		int bad = 0;
		for (int i = 0; i < T; ++i)
		{
			const uint32_t n = ranges[i].y - ranges[i].x;
			sum += (n + (1u << image.bucket_shift) - 1u) >> image.bucket_shift;
			bad += got[i] != sum;
			if (n > image.tile_split_depth)
				splits += FORWARD::tileSplitCount(n, image.tile_split_len);
			else
				bad += first[i] != (FORWARD::kNoTileSplit | (uint32_t)image.bucket_shift);
		}
		bad += tail.tile_split_count != splits || tail.image_plan.x != image.tile_split_len || splits > cap;
		if (bad || cudaGetLastError() != cudaSuccess)
		{
			std::printf("FAIL bucket offsets of %d tiles: %d wrong\n", T, bad);
			++wrong;
		}
		cudaFree(state.ranges); cudaFree(state.bucket_offsets); cudaFree(state.bucket_scan_status);
		cudaFree(split.tile_split_first); cudaFree(split.tile_split_list);
		cudaFree(split.tile_split_local_T_ready); cudaFree(split.tile_split_color_ready);
	}
	std::printf("%s bucket offsets: %d of %zu sizes wrong\n", wrong ? "FAIL" : "ok  ", wrong, sizeof sizes / sizeof sizes[0]);
	return wrong != 0;
}
