// Brimir: VDP1 bucket pass, first level of the exclusive scan of the per-unit fragment counts (GPU stage 2; research
// section 4.3). Brimir only.
//
// Dispatched indirectly (g_batchState kBatchStateBucketArgs: ceil(blocks / 64) groups): thread i scans the counts of
// block b = unitLo / 64 + i of the batch's unit range, units [64 b, 64 b + 64): g_unitOffsets[u] = the counts of the
// block's units before u, g_scanSums[b] = the block's total.
// cs_vdp1_bucket_sums.hlsl (N x: cs_vdp1_bucket_sums_nx*.hlsl) then turns the range's g_scanSums into the blocks'
// exclusive prefix, so unit u's bucket starts at g_scanSums[u / 64] + g_unitOffsets[u] (the scatter and resolve passes
// add the two). Blocks outside the range hold no fragment and are not used. Most units of a range hold none either:
// where four units in a row are empty their offsets, which nothing reads, are not written. One thread per block, with
// neither shared memory nor barriers, takes a third of the time of a shared-memory scan on a mobile GPU.
// Bindings (vdp1_bindings.hpp kBucketBindings): unit counts (17), scan sums (20), unit offsets (21), batch state (22).
// No push constants.

#include "vdp1_defs.hlsli"

RWByteAddressBuffer g_unitCounts : register(u1);
RWStructuredBuffer<uint> g_scanSums : register(u4);
RWByteAddressBuffer g_unitOffsets : register(u5);
RWStructuredBuffer<uint> g_batchState : register(u6);

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    uint counts, offsets, sums, words, stride;
    g_unitCounts.GetDimensions(counts);
    g_unitOffsets.GetDimensions(offsets);
    g_scanSums.GetDimensions(sums, stride);
    g_batchState.GetDimensions(words, stride);
    if (words <= kBatchStateUnitHi) {
        return;
    }
    const uint block = (g_batchState[kBatchStateUnitLo] >> 6) + id.x;
    const uint blocks = min((g_batchState[kBatchStateUnitHi] + 63) >> 6, min(kMaxNxUnitCount / 64, sums));
    if (block >= min(blocks, min(counts, offsets) / 256)) {
        return;
    }
    uint sum = 0;
    for (uint i = 0; i < 16; ++i) {
        const uint at = block * 256 + i * 16; // four units
        const uint4 count = g_unitCounts.Load4(at);
        if (any(count != 0)) {
            const uint4 before = uint4(sum, sum + count.x, sum + count.x + count.y, sum + count.x + count.y + count.z);
            g_unitOffsets.Store4(at, before);
            sum = before.w + count.w;
        }
    }
    g_scanSums[block] = sum;
}
