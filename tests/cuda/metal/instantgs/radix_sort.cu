// InstantGS's radix_sort.h (common/radix_sort.cu of github.com/jonggul2/InstantGS at e2a14b9) without CUB's onesweep agents and
// without a lookback, for a GPU that promises no forward progress between blocks (docs/notes/cuda-metal.md). A stable LSD sort
// of 8-bit digits in three launches a pass: each block counts its tile, one block scans the counts, each block writes its
// tile's keys out, a warp ranking 32 of them at a time among themselves. The counts of a pass are where the header's layout has
// that pass's lookback words, one word per digit and tile, so the header's TempStorage, sizes and ClearPlan are used as they
// are (nothing here needs the clear).
#include "common/radix_sort.h"
#include <cuda_runtime.h>

#include "common/cuda.cuh"

namespace radix_sort {

constexpr int kThreads = kRadixDigits;
constexpr int kItems = kTileItems / kThreads;
static_assert(kThreads == 256 && kItems * kThreads == kTileItems, "a tile is 256 threads of 16 keys");

// the sum of the values of the threads before this one; total: of all of them
__device__ __forceinline__ int blockExclusive(const int value, int (&warp_total)[kThreads / 32], int& total)
{
	const int lane = threadIdx.x & 31, warp = threadIdx.x >> 5;
	const int inclusive = warpInclusiveSum(value, lane);
	__syncthreads();
	if (lane == 31)
		warp_total[warp] = inclusive;
	__syncthreads();
	const int mine = lane < kThreads / 32 ? warp_total[lane] : 0;
	const int through = warpInclusiveSum<int, kThreads / 32>(mine, lane);
	total = __shfl_sync(kFullMask, through, kThreads / 32 - 1);
	return __shfl_sync(kFullMask, through - mine, warp) + inclusive - value;
}

__global__ void __launch_bounds__(kThreads)
countKernel(unsigned int* d_table, const KeyT* d_keys, const unsigned int* d_count, unsigned int cap, int current_bit,
	int num_bits)
{
	__shared__ int hist[kRadixDigits];
	const unsigned int n = clampedCount(d_count, cap), first = blockIdx.x * kTileItems;
	const unsigned int mask = (1u << num_bits) - 1u;
	if (first >= n)
		return;   // the scan reads the tiles with keys only
	hist[threadIdx.x] = 0;
	__syncthreads();
	#pragma unroll
	for (int u = 0; u < kItems; ++u)
	{
		const unsigned int at = first + u * kThreads + threadIdx.x;
		if (at < n)
			atomicAdd(hist + ((unsigned int)(d_keys[at] >> current_bit) & mask), 1);
	}
	__syncthreads();
	d_table[threadIdx.x * gridDim.x + blockIdx.x] = (unsigned int)hist[threadIdx.x];
}

// one block; thread d has digit d: the counts of the tiles become where each tile's keys of that digit go. The table has a
// column for each of the capacity's tiles (blocks); the ones past the last key are not read
__global__ void __launch_bounds__(kThreads)
scanKernel(unsigned int* d_table, unsigned int blocks, const unsigned int* d_count, unsigned int cap)
{
	__shared__ int warp_total[kThreads / 32];
	unsigned int* const row = d_table + (size_t)threadIdx.x * blocks;
	const unsigned int used = (clampedCount(d_count, cap) + kTileItems - 1u) / kTileItems;
	int sum = 0, all;
	for (unsigned int b = 0; b < used; ++b)
		sum += (int)row[b];
	unsigned int run = (unsigned int)blockExclusive(sum, warp_total, all);
	for (unsigned int b = 0; b < used; ++b)
	{
		const unsigned int count = row[b];
		row[b] = run;
		run += count;
	}
}

constexpr int kWarps = kThreads / 32;
constexpr int kWarpItems = kTileItems / kWarps;

// A warp has 512 keys of the tile in their order, 32 a round. where[w][d] is first how many keys of digit d warp w has, then
// how many the warps before it have, and from there on where in the tile's keys of digit d the warp's next one goes.
__global__ void __launch_bounds__(kThreads)
scatterKernel(const unsigned int* d_table, KeyT* d_keys_out, const KeyT* d_keys_in, const unsigned int* d_count,
	unsigned int cap, int current_bit, int num_bits)
{
	__shared__ unsigned int where[kWarps][kRadixDigits];
	const unsigned int n = clampedCount(d_count, cap), first = blockIdx.x * kTileItems;
	if (first >= n)
		return;
	const unsigned int members = min(n - first, (unsigned int)kTileItems);
	const unsigned int mask = (1u << num_bits) - 1u;
	const unsigned int lane = threadIdx.x & 31u, warp = threadIdx.x >> 5;
	#pragma unroll
	for (int w = 0; w < kWarps; ++w)
		where[w][threadIdx.x] = 0u;
	__syncthreads();
	for (int r = 0; r < kWarpItems / 32; ++r)
	{
		const unsigned int p = warp * kWarpItems + r * 32 + lane;
		if (p < members)
			atomicAdd(&where[warp][(unsigned int)(d_keys_in[first + p] >> current_bit) & mask], 1u);
	}
	__syncthreads();
	unsigned int run = d_table[(size_t)threadIdx.x * gridDim.x + blockIdx.x];
	#pragma unroll
	for (int w = 0; w < kWarps; ++w)
	{
		const unsigned int count = where[w][threadIdx.x];
		where[w][threadIdx.x] = run;
		run += count;
	}
	__syncthreads();
	for (int r = 0; r < kWarpItems / 32; ++r)
	{
		const unsigned int p = warp * kWarpItems + r * 32 + lane;
		const bool valid = p < members;
		const KeyT key = valid ? d_keys_in[first + p] : KeyT(0);
		const unsigned int d = (unsigned int)(key >> current_bit) & mask;
		unsigned int same = __ballot_sync(kFullMask, valid);   // the lanes with this lane's digit
		#pragma unroll
		for (int b = 0; b < kRadixBits; ++b)
		{
			const unsigned int ones = __ballot_sync(kFullMask, (d >> b) & 1u);
			same &= ((d >> b) & 1u) != 0u ? ones : ~ones;
		}
		const unsigned int rank = __popc(same & ((1u << lane) - 1u));
		const unsigned int at = where[warp][d];
		__syncwarp();
		if (valid)
		{
			d_keys_out[at + rank] = key;
			if (rank == 0u)
				where[warp][d] = at + __popc(same);
		}
		__syncwarp();
	}
}

template <class Launch>
static void sortKeysWith(Launch&& launch, const SortScratch& scratch, const KeyT* d_keys_in, KeyT* d_keys_out,
	KeyT* d_keys_spare, unsigned int cap, const unsigned int* d_count, int begin_bit, int end_bit)
{
	const auto& [L, storage, num_passes] = scratch;
	const unsigned int blocks = (unsigned int)onesweepBlocks(cap);
	if (blocks == 0u)
		return;
	const KeyT* kin = d_keys_in;
	for (int pass = 0, bit = begin_bit; bit < end_bit; bit += kRadixBits, ++pass)
	{
		const int num_bits = end_bit - bit < kRadixBits ? end_bit - bit : kRadixBits;
		KeyT* const kout = ((num_passes - 1 - pass) % 2) == 0 ? d_keys_out : d_keys_spare;
		unsigned int* const table = reinterpret_cast<unsigned int*>(
			reinterpret_cast<char*>(storage.lookback) + (size_t)pass * L.lookback_bytes);
		launch(countKernel, dim3(blocks), dim3(kThreads), 0u, table, kin, d_count, cap, bit, num_bits);
		launch(scanKernel, dim3(1u), dim3(kThreads), 0u, table, blocks, d_count, cap);
		launch(scatterKernel, dim3(blocks), dim3(kThreads), 0u, table, kout, kin, d_count, cap, bit, num_bits);
		kin = kout;
	}
}

void record(launch_graph::List& list, const SortScratch& scratch, const KeyT* d_keys_in, KeyT* d_keys_out,
	KeyT* d_keys_spare, unsigned int cap, const unsigned int* d_count, int begin_bit, int end_bit)
{
	sortKeysWith(launch_graph::Recorder{list}, scratch, d_keys_in, d_keys_out, d_keys_spare, cap, d_count, begin_bit,
		end_bit);
}

void sortKeys(void* d_temp, Scratch, const KeyT* d_keys_in, KeyT* d_keys_out, KeyT* d_keys_spare, unsigned int cap,
	const unsigned int* d_count, int begin_bit, int end_bit, cudaStream_t stream)
{
	sortKeysWith([stream](auto kernel, dim3 grid, dim3 block, unsigned int smem, auto... args)
		{ launch_graph::launchKernel(stream, kernel, grid, block, smem, args...); },
		bindScratch(d_temp, cap, begin_bit, end_bit), d_keys_in, d_keys_out, d_keys_spare, cap, d_count, begin_bit, end_bit);
}

void loadRecordKernels()
{
	loadKernels("radix sort kernel load", countKernel, scanKernel, scatterKernel);
}

void loadSortKeysKernels()
{
	loadKernels("radix sort kernel load", countKernel, scanKernel, scatterKernel);
}

}
