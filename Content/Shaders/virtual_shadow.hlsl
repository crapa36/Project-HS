#define HS_VSM_COMPUTE
#include "virtual_shadow_abi.hlsli"
struct PageEntry
{
    int x, y; uint level, physical;
    uint epoch, flags, publication, reserved;
};
struct ResidentPage
{
    int2 key;
    uint level, state;
};
static const uint ResidentEmpty = 0u, ResidentDirty = 1u, ResidentValid = 2u;
// state bits 0-1 hold the kind above. Bit 2 records that the dynamic bank tile
// holds dynamic-caster texels on top of its static seed; a tile without them
// still equals its static seed and needs no per-frame reseed.
static const uint ResidentKindMask = 3u, ResidentDynamicOccupied = 4u;
struct Caster
{
    float4 current_bounds, previous_bounds;
    uint4 draw; // instance, generation, source ref, canonical geometry record
    uint4 properties; // flags (present 1, previous 2, static 4, baked 64, fine levels only 128), draw group, packed world half extents (zero uses sphere), next changed static caster
};
struct Receiver { float4 minimum, maximum; };
struct DrawRecord
{
    uint geometry_record, source_ref, instance_index, instance_generation;
    uint page_entry, layer, draw_group, reserved;
};
HS_VSM_DECLARE_COMPUTE_BINDINGS
groupshared uint AdmissionFirstFailure, AdmissionImpossible;

// Page flags: requested 1, static redraw 2, dynamic redraw 4, overflow 8.
float3 LightPosition(float3 world)
{
    return float3(dot(world, LightRight.xyz), dot(world, LightUp.xyz), dot(world, LightForward.xyz));
}
uint EntryForKey(int2 key, uint level)
{
    const int2 local = key - Windows[level].xy;
    if (any(local < 0) || any(local >= Windows[level].z)) return 0xffffffffu;
    return uint(Windows[level].w + local.y * Windows[level].z + local.x);
}
uint RequestWord(uint rank)
{
    if(BakedDepth.z==0.0) return rank;
    // Native clipmap ranges begin on request-word boundaries.
    // Reserve the coarsest paged level first, including when the fixed root replaces level 2.
    const uint first_word=uint(Windows[RootOptions.w!=0u ? 1u : 2u].w)>>5u;
    if (rank < Frame.z - first_word) return first_word + rank;
    const uint fine_word = rank - (Frame.z - first_word);
    if (RootOptions.w == 0u) return fine_word;
    // Spend a limited draw budget near the clipmap center first.
    const uint middle = first_word / 2u;
    return (fine_word & 1u) != 0u ? middle - (fine_word + 1u) / 2u : middle + fine_word / 2u;
}
bool Requested(uint entry)
{
    return entry != 0xffffffffu && (Requests.Load((entry >> 5u) * 4u) & (1u << (entry & 31u))) != 0u;
}
// Pop in ascending bit order; callers guard unused bits in the last word.
uint PopRequestedEntry(uint word, inout uint mask)
{
    const uint entry = word * 32u + uint(firstbitlow(mask));
    mask &= mask - 1u;
    return entry;
}
uint PageWordMask(uint word, uint first, uint last)
{
    const uint left = word == (first >> 5u) ? 0xffffffffu << (first & 31u) : 0xffffffffu;
    const uint right = word == (last >> 5u) ? 0xffffffffu >> (31u - (last & 31u)) : 0xffffffffu;
    return left & right;
}
// Cache the common 36-word map without reserving shared memory for every supported profile.
groupshared uint FeedbackRequests[64];
void BeginFeedbackRequests(uint lane)
{
    FeedbackRequests[lane] = 0u;
    GroupMemoryBarrierWithGroupSync();
}
void RequestBits(uint word, uint mask)
{
    uint ignored;
    if (word < 64u) InterlockedOr(FeedbackRequests[word], mask, ignored);
    else Requests.InterlockedOr(word * 4u, mask, ignored);
}
// Coherent receiver tiles map to a few request words. Merge lanes sharing a word
// before one groupshared OR; OR is order independent, so the flushed map is unchanged.
void WaveRequest(uint entry)
{
    if (entry == 0xffffffffu) return;
    const uint word = entry >> 5u, bit = 1u << (entry & 31u);
    [loop] for (;;)
    {
        if (WaveReadLaneFirst(word) == word)
        {
            const uint bits = WaveActiveBitOr(bit);
            if (WaveIsFirstLane()) RequestBits(word, bits);
            break;
        }
    }
}
void FlushFeedbackRequests(uint lane)
{
    GroupMemoryBarrierWithGroupSync();
    const uint mask = FeedbackRequests[lane];
    if (mask != 0u)
    {
        uint ignored;
        Requests.InterlockedOr(lane * 4u, mask, ignored);
    }
}
float2 ReceiverAxisBounds(Receiver box, float3 axis)
{
    const float3 lo = box.minimum.xyz, hi = box.maximum.xyz;
    const float3 first = float3(axis.x < 0 ? hi.x : lo.x, axis.y < 0 ? hi.y : lo.y, axis.z < 0 ? hi.z : lo.z);
    const float3 last = float3(axis.x < 0 ? lo.x : hi.x, axis.y < 0 ? lo.y : hi.y, axis.z < 0 ? lo.z : hi.z);
    return float2(dot(first, axis), dot(last, axis));
}
float2 PageAxisBounds(int key, float side, float guard)
{
    const float lower = float(key) * side - guard;
    return float2(lower, lower + side + 2.0 * guard);
}
float CasterProjectionPad(float4 sphere)
{
    return (dot(abs(sphere.xyz), float3(1, 1, 1)) + sphere.w + 1.0) * 2e-6;
}
bool SphereOverlaps(float4 sphere, ResidentPage page)
{
    const float3 light = LightPosition(sphere.xyz);
    const float guard = Clipmaps[page.level].y * 2.0;
    const float padded_radius = sphere.w + CasterProjectionPad(sphere);
    const float2 x = PageAxisBounds(page.key.x, Clipmaps[page.level].x, guard);
    const float2 y = PageAxisBounds(page.key.y, Clipmaps[page.level].x, guard);
    return sphere.w >= 0.0 && light.x + padded_radius >= x.x && light.y + padded_radius >= y.x &&
        light.x - padded_radius <= x.y && light.y - padded_radius <= y.y && light.z + padded_radius >= Depth.x &&
        light.z - padded_radius <= Depth.x + Depth.w;
}
// Binary searches use the same inclusive float boundaries as SphereOverlaps.
bool CandidateAxisRange(float minimum, float maximum, int origin, int side, float page_side,
    float guard, out int first, out int last)
{
    first = 0; last = side - 1;
    const float2 first_bounds = PageAxisBounds(origin, page_side, guard);
    const float2 last_bounds = PageAxisBounds(origin + side - 1, page_side, guard);
    if (!(maximum >= first_bounds.x && minimum <= last_bounds.y)) return false;
    int lo = 0, hi = side;
    while (lo < hi)
    {
        const int mid = (lo + hi) / 2;
        if (minimum <= PageAxisBounds(origin + mid, page_side, guard).y) hi = mid;
        else lo = mid + 1;
    }
    first = lo;
    lo = 0; hi = side;
    while (lo < hi)
    {
        const int mid = (lo + hi) / 2;
        if (maximum >= PageAxisBounds(origin + mid, page_side, guard).x) lo = mid + 1;
        else hi = mid;
    }
    last = lo - 1;
    return first <= last;
}
uint PageDrawCountOffset(uint entry, uint segment)
{
    return (entry * Frame.w + segment) * 4u;
}
[numthreads(64, 1, 1)]
void InitCS(uint3 tid : SV_DispatchThreadID)
{
    const uint id = tid.x;
    if (id < Frame.z)
    {
        // Only the paged fallback needs the entire coarse window guaranteed.
        const uint coarse_word = uint(Windows[2].w) >> 5u;
        const bool guaranteed = BakedDepth.z != 0.0 && BakedDepth.w == 0.0 && RootOptions.w == 0u && Options.y != 0u;
        Requests.Store(id * 4u, guaranteed && id >= coarse_word ? 0xffffffffu : 0u);
    }
    if (id < Frame.w + 2u) CommandCounts.Store(id * 4u, 0u);
    if (id < Frame.w)
    {
        const uint segment_offset = id * 32u;
        const uint first = CommandSegments.Load(segment_offset);
        const uint capacity = CommandSegments.Load(segment_offset + 4u);
        if (capacity != 0u && CommandSegments.Load(segment_offset + 24u) == 0u)
        {
            const uint offset = first * 24u;
            IndexedCommands.Store4(offset, uint4(0x80000000u | first,
                CommandSegments.Load(segment_offset + 8u), 0u,
                CommandSegments.Load(segment_offset + 12u)));
            IndexedCommands.Store2(offset + 16u,
                uint2(CommandSegments.Load(segment_offset + 16u), 0u));
        }
    }
    if (id < Counts.z)
    {
        // One page thread clears its complete row without enlarging dispatch X.
        for (uint segment = 0u; segment < Frame.w; ++segment)
            PageDrawCounts.Store(PageDrawCountOffset(id, segment), 0u);
        PageEntry page = (PageEntry)0;
        page.physical = 0xffffffffu; page.epoch = Identity.w;
        [unroll] for (uint level = 0; level < 3; ++level)
            if (id >= uint(Windows[level].w) && id < uint(Windows[level].w + Windows[level].z * Windows[level].z))
            {
                const uint local = id - uint(Windows[level].w);
                page.x = Windows[level].x + int(local % uint(Windows[level].z));
                page.y = Windows[level].y + int(local / uint(Windows[level].z));
                page.level = level;
            }
        PageTable[id] = page;
    }
    if (Options.x != 0u && id < Counts.w)
    {
        // Every epoch change resets all physical slots before residency runs.
        Residents[id] = (ResidentPage)0;
    }
}
[numthreads(8, 8, 1)]
void FeedbackCS(uint3 tid : SV_DispatchThreadID, uint lane : SV_GroupIndex)
{
    if (Options.y == 0u) return;
    const uint paged_levels = RootOptions.w != 0u ? 2u : 3u;
    BeginFeedbackRequests(lane);
    // Collect this texel's (at most three) entries, then merge them across the wave.
    uint coarse_request = 0xffffffffu, fine_request = 0xffffffffu, blend_request = 0xffffffffu;
    if (tid.x < Limits.z && tid.y < Limits.w)
    {
        const float depth = ReceiverDepth.Load(int3(tid.xy, 0));
        if (depth > 0.0 && isfinite(depth))
        {
            const float2 uv = (float2(tid.xy) + 0.5) / float2(Limits.zw);
            float4 position = mul(float4(uv * float2(2, -2) + float2(-1, 1), depth, 1), InverseViewProjection);
            if (abs(position.w) > 1e-8 && all(isfinite(position)))
            {
                const float3 light = LightPosition(position.xyz / position.w + ViewOrigin.xyz);
                if(BakedDepth.z!=0.0 && paged_levels==3u) coarse_request = EntryForKey(int2(floor(light.xy/Clipmaps[2].x)),2u);
                [unroll(3)] for (uint level = 0; level < paged_levels; ++level)
                {
                    const float2 cell_world = light.xy / Clipmaps[level].x;
                    const uint entry = EntryForKey(int2(floor(cell_world)), level);
                    if (entry != 0xffffffffu)
                    {
                        fine_request = entry;
                        const float2 cell = cell_world - float2(Windows[level].xy);
                        const float edge = min(min(cell.x, cell.y), min(Windows[level].z - cell.x, Windows[level].z - cell.y));
                        const float blend_pages = max(1.0, float(Windows[level].z) * 0.125);
                        if (level + 1u < paged_levels && edge < blend_pages)
                            blend_request = EntryForKey(int2(floor(light.xy / Clipmaps[level + 1u].x)), level + 1u);
                        break;
                    }
                }
            }
        }
    }
    WaveRequest(coarse_request);
    WaveRequest(fine_request);
    WaveRequest(blend_request);
    // One GPU thread per transparent/volumetric AABB, independent of opaque HZB.
    const uint receiver = tid.y * ((Limits.z + 7u) & ~7u) + tid.x;
    // The fixed root covers the full fog frustum. Visible surfaces and bounded volumes still request fine pages.
    if (receiver < Counts.y && receiver != Limits.y)
    {
        const Receiver box = Receivers[receiver];
        const float2 x_bounds = ReceiverAxisBounds(box, LightRight.xyz);
        const float2 y_bounds = ReceiverAxisBounds(box, LightUp.xyz);
        const float2 lower = float2(x_bounds.x, y_bounds.x), upper = float2(x_bounds.y, y_bounds.y);
        // Request every overlapping paged level; transparent fragments and froxels can
        // later select any valid resident level at their own world position.
        [unroll(3)] for (uint level = 0; level < paged_levels; ++level)
        {
            const int2 first = max(int2(floor(lower / Clipmaps[level].x)), Windows[level].xy);
            const int2 last = min(int2(floor(upper / Clipmaps[level].x)), Windows[level].xy + Windows[level].z - 1);
            if (first.x > last.x) continue;
            for (int y = first.y; y <= last.y; ++y)
            {
                const int row = Windows[level].w + (y - Windows[level].y) * Windows[level].z;
                const uint begin = uint(row + (first.x - Windows[level].x));
                const uint end = begin + uint(last.x - first.x);
                for (uint word = begin >> 5u; word <= (end >> 5u); ++word)
                    RequestBits(word, PageWordMask(word, begin, end));
            }
        }
    }
    FlushFeedbackRequests(lane);
}
[numthreads(64, 1, 1)]
void ResidentCS(uint3 tid : SV_DispatchThreadID)
{
    // Phase zero invalidates physical pages in parallel and reconnects their
    // absolute keys to the new window. Unique physical ownership means the
    // frame-table mapping has exactly one writer for each resident key.
    if (ClearEntry == 0u)
    {
        const uint p = tid.x;
        if (p >= Counts.w) return;
        ResidentPage resident = Residents[p];
        const uint kind = resident.state & ResidentKindMask;
        if (kind == ResidentEmpty) return;
        if (kind == ResidentValid) for (uint c = Limits.x; c < Counts.x; c = Casters[c].properties.w)
        {
            const uint f = Casters[c].properties.x;
            if (((f & 1u) != 0u && SphereOverlaps(Casters[c].current_bounds, resident)) ||
                ((f & 2u) != 0u && SphereOverlaps(Casters[c].previous_bounds, resident)))
            {
                resident.state = (resident.state & ~ResidentKindMask) | ResidentDirty;
                Residents[p].state = resident.state;
                break;
            }
        }
        const uint entry = EntryForKey(resident.key, resident.level);
        if (entry != 0xffffffffu)
        {
            PageTable[entry].physical = p;
            if (Requested(entry))
                PageTable[entry].flags = (resident.state & ResidentKindMask) == ResidentValid ? 5u : 7u;
        }
        return;
    }
    // The UAV boundary between phases completes invalidation/mapping. A single
    // monotonic free-slot scan allocates without races in O(entries+physical).
    if (tid.x != 0u) return;
    if (Options.y == 0u) return;
    uint free_cursor = 0u;
    // Requests are immutable here. Preserve ascending entry/allocation order,
    // while reading each request word once and skipping its unrequested pages.
    for (uint rank = 0u; rank < Frame.z && free_cursor < Counts.w; ++rank)
    {
        const uint word=RequestWord(rank);
        uint mask = Requests.Load(word * 4u);
        while (mask != 0u)
        {
            const uint entry = PopRequestedEntry(word, mask);
            if (entry >= Counts.z) continue;
            PageEntry page = PageTable[entry];
            if (page.physical != 0xffffffffu) continue;
            for (; free_cursor < Counts.w; ++free_cursor)
            {
                const ResidentPage old = Residents[free_cursor];
                const uint old_entry = (old.state & ResidentKindMask) == ResidentEmpty ? 0xffffffffu : EntryForKey(old.key, old.level);
                if (!Requested(old_entry) || (BakedDepth.z != 0.0 && page.level == 2u && old.level != 2u))
                {
                    if (old_entry != 0xffffffffu)
                    {
                        PageTable[old_entry].physical = 0xffffffffu;
                        PageTable[old_entry].flags = 0u;
                    }
                    break;
                }
            }
            if (free_cursor == Counts.w) return;
            ResidentPage fresh = {int2(page.x, page.y), page.level, ResidentDirty};
            Residents[free_cursor] = fresh;
            PageTable[entry].physical = free_cursor++;
            PageTable[entry].flags = 7u;
        }
    }
}
// Scatter reserves slots on a handful of per-segment counters. One atomic per
// counter present in the wave hands out the same contiguous slot ranges.
uint WaveCounterSlot(uint address)
{
    uint slot = 0u;
    [loop] for (;;)
    {
        if (WaveReadLaneFirst(address) == address)
        {
            uint base = 0u;
            const uint count = WaveActiveCountBits(true);
            if (WaveIsFirstLane()) CommandCounts.InterlockedAdd(address, count, base);
            slot = WaveReadLaneFirst(base) + WavePrefixCountBits(true);
            break;
        }
    }
    return slot;
}
void WaveCommandCountMax(uint address, uint value)
{
    [loop] for (;;)
    {
        if (WaveReadLaneFirst(address) == address)
        {
            const uint maximum = WaveActiveMax(value);
            if (WaveIsFirstLane())
            {
                uint ignored;
                IndexedCommands.InterlockedMax(address, maximum, ignored);
            }
            break;
        }
    }
}
void CullPageCaster(uint entry, Caster caster, uint layer, uint segment)
{
    const PageEntry page = PageTable[entry];
    if (page.physical == 0xffffffffu || (page.flags & 1u) == 0u) return;
    if (ClearEntry != 0u && (page.flags & 8u) != 0u) return;
    if (layer == 0u && ((page.flags & 2u) == 0u ||
        ((caster.properties.x & 64u) != 0u && BakedDepth.z != 0.0 && page.level == 2u))) return;
    if (ClearEntry == 0u)
    {
        uint ignored;
        PageDrawCounts.InterlockedAdd(PageDrawCountOffset(entry, segment), 1u, ignored);
        return;
    }
    // Admission completes globally before scatter. Rejected pages emit no
    // commands, so every remaining page fits completely in every segment.
    // Per-lane slots keep the record order the bank raster is fastest with;
    // wave-contiguous slots measured ~25% slower in DynamicBank.
    uint slot;
    CommandCounts.InterlockedAdd(segment * 4u, 1u, slot);
    const uint segment_offset = segment * 32u;
    const uint first = CommandSegments.Load(segment_offset);
    const uint capacity = CommandSegments.Load(segment_offset + 4u);
    if (slot >= capacity || first >= Options.z || slot >= Options.z - first)
    {
        // Unreachable when the shared candidate predicate matches the counts.
        uint ignored;
        InterlockedOr(PageTable[entry].flags, 8u, ignored);
        return;
    }
    const uint record_index = first + slot;
    DrawRecord record;
    record.geometry_record = caster.draw.w; record.source_ref = caster.draw.z;
    record.instance_index = caster.draw.x; record.instance_generation = caster.draw.y;
    record.page_entry = entry; record.layer = layer; record.draw_group = caster.properties.y; record.reserved = 0;
    DrawRecords[record_index] = record;
    if (CommandSegments.Load(segment_offset + 24u) == 0u)
        WaveCommandCountMax(first * 24u + 8u, slot + 1u);
    else MeshCommands.Store4(record_index * 16u,
        uint4(0x80000000u | record_index, CommandSegments.Load(segment_offset + 20u), 1u, 1u));
}
void CullCasterCandidates(uint caster_index)
{
    const Caster caster = Casters[caster_index];
    if ((caster.properties.x & 1u) == 0u || caster.current_bounds.w < 0.0) return;
    const float3 light = LightPosition(caster.current_bounds.xyz);
    const float radius = caster.current_bounds.w;
    // Round outward for the light basis, world projection and page edge arithmetic.
    const float projection_pad = CasterProjectionPad(caster.current_bounds);
    const float padded_radius = radius + projection_pad;
    if (!(light.z + padded_radius >= Depth.x && light.z - padded_radius <= Depth.x + Depth.w)) return;
    const uint layer = (caster.properties.x & 4u) != 0u ? 0u : 1u;
    const uint segment = layer * (Frame.w / 2u) + caster.properties.y;
    float2 span = padded_radius.xx;
    const uint packed = caster.properties.z;
    if (packed != 0u)
    {
        const float3 extent = float3(uint3(packed, packed >> 10u, packed >> 20u) & 1023u) * (radius / 1023.0);
        span = min(span, float2(dot(abs(LightRight.xyz), extent), dot(abs(LightUp.xyz), extent)) + projection_pad);
    }
    // Wind ground cover (flag 128) is sub-texel at the coarse level and root.
    const uint levels = RootOptions.w != 0u || (caster.properties.x & 128u) != 0u ? 2u : 3u;
    [unroll(3)] for (uint level = 0u; level < levels; ++level)
    {
        const int side = Windows[level].z;
        const float page_side = Clipmaps[level].x, guard = Clipmaps[level].y * 2.0;
        int first_x, last_x, first_y, last_y;
        if (!CandidateAxisRange(light.x - span.x, light.x + span.x, Windows[level].x,
            side, page_side, guard, first_x, last_x) ||
            !CandidateAxisRange(light.y - span.y, light.y + span.y, Windows[level].y,
            side, page_side, guard, first_y, last_y)) continue;
        for (int y = first_y; y <= last_y; ++y)
        {
            const float2 row = PageAxisBounds(Windows[level].y + y, page_side, guard);
            const float dy = max(max(row.x - light.y, light.y - row.y), 0.0);
            const uint first_entry = uint(Windows[level].w + y * side + first_x);
            const uint last_entry = uint(Windows[level].w + y * side + last_x);
            const uint first_word = first_entry >> 5u, last_word = last_entry >> 5u;
            for (uint word = first_word; word <= last_word; ++word)
            {
                uint mask = Requests.Load(word * 4u) & PageWordMask(word, first_entry, last_entry);
                while (mask != 0u)
                {
                    const uint entry = PopRequestedEntry(word, mask);
                    const int x = Windows[level].x + first_x + int(entry - first_entry);
                    const float2 column = PageAxisBounds(x, page_side, guard);
                    const float dx = max(max(column.x - light.x, light.x - column.y), 0.0);
                    if (dx * dx + dy * dy <= padded_radius * padded_radius)
                        CullPageCaster(entry, caster, layer, segment);
                }
            }
        }
    }
}
// One lane owns each static/dynamic draw segment. Resolve pages in priority order.
[numthreads(256, 1, 1)]
void AdmitCS(uint segment : SV_GroupIndex)
{
    uint remaining = segment < Frame.w ? CommandSegments.Load(segment * 32u + 4u) : 0u;
    for (uint rank = 0; rank < Frame.z; ++rank)
    {
        const uint word = RequestWord(rank);
        const uint requests = Requests.Load(word * 4u);
        for (uint half_word = 0; half_word < 32u; half_word += 16u)
        {
            uint pending = (requests >> half_word) & 0xffffu;
            if (!pending) continue;
            const uint first_entry = word * 32u + half_word;
            uint cost[16];
            [unroll] for (uint bit = 0; bit < 16u; ++bit)
                // Only pending bits ever read their cost; pending never gains bits.
                cost[bit] = segment < Frame.w && (pending & (1u << bit)) != 0u && first_entry + bit < Counts.z
                    ? PageDrawCounts.Load(PageDrawCountOffset(first_entry + bit, segment)) : 0u;
            while (pending)
            {
                if (segment == 0u) { AdmissionFirstFailure = 16u; AdmissionImpossible = 0u; }
                GroupMemoryBarrierWithGroupSync();
                uint sum = 0u, first = 16u, impossible = 0u;
                [unroll] for (uint bit = 0; bit < 16u; ++bit)
                {
                    const uint count = (pending & (1u << bit)) != 0u ? cost[bit] : 0u;
                    sum += count;
                    if (sum > remaining) first = min(first, bit);
                    if (count > remaining) impossible |= 1u << bit;
                }
                if (first < 16u) InterlockedMin(AdmissionFirstFailure, first);
                if (impossible) InterlockedOr(AdmissionImpossible, impossible);
                GroupMemoryBarrierWithGroupSync();
                // Every page before the first failure fits every segment. A page that
                // cannot fit even the opening balance can never fit later in this word.
                const uint stop = AdmissionFirstFailure;
                const uint prefix = (1u << stop) - 1u;
                const uint rejected = AdmissionImpossible | ((1u << stop) & pending);
                if (segment < 16u && (rejected & (1u << segment)))
                    PageTable[first_entry + segment].flags |= 8u;
                if (stop == 16u) remaining -= sum;
                else
                {
                    [unroll] for (uint bit = 0; bit < 16u; ++bit)
                        if (((pending & prefix) & (1u << bit)) != 0u) remaining -= cost[bit];
                }
                pending &= ~(prefix | rejected);
                GroupMemoryBarrierWithGroupSync();
            }
        }
    }
}
[numthreads(64, 1, 1)]
void CullCS(uint3 tid : SV_DispatchThreadID)
{
    // The b1 root constant selects fine count/scatter (0, 2)
    // or current-root initialization/emission (3..4).
    if (ClearEntry == 3u)
    {
        if (tid.x < Frame.w / 2u)
        {
            CommandCounts.Store((RootOptions.w + tid.x) * 4u, 0u);
            const uint segment_offset = (Frame.w + tid.x) * 32u;
            const uint first = CommandSegments.Load(segment_offset);
            const uint capacity = CommandSegments.Load(segment_offset + 4u);
            if (capacity != 0u && CommandSegments.Load(segment_offset + 24u) == 0u)
            {
                const uint root_first = Options.z + first;
                const uint offset = root_first * 24u;
                // Each root segment reserves exactly its group's present, unbaked casters.
                IndexedCommands.Store4(offset, uint4(0x80000000u | root_first,
                    CommandSegments.Load(segment_offset + 8u), capacity,
                    CommandSegments.Load(segment_offset + 12u)));
                IndexedCommands.Store2(offset + 16u,
                    uint2(CommandSegments.Load(segment_offset + 16u), 0u));
            }
        }
        if (tid.x == 0u)
        {
            PageEntry root = {0, 0, 3u, 0xffffffffu, Identity.w, 0u, 1u, 0u};
            PageTable[Counts.z] = root;
        }
        return;
    }
    if (ClearEntry == 4u)
    {
        if (tid.x >= Counts.x) return;
        const Caster caster = Casters[tid.x];
        // Baked static geometry already occupies the root's static bank.
        // Wind ground cover (128) never draws into the root.
        if ((caster.properties.x & 193u) != 1u) return;
        const uint group = caster.properties.y;
        if (group >= Frame.w / 2u)
        {
            uint ignored; InterlockedOr(PageTable[Counts.z].flags, 8u, ignored);
            return;
        }
        const uint segment_offset = (Frame.w + group) * 32u;
        const uint first = CommandSegments.Load(segment_offset);
        const uint capacity = CommandSegments.Load(segment_offset + 4u);
        const uint slot = WaveCounterSlot((RootOptions.w + group) * 4u);
        if (slot >= capacity || first >= Counts.x || slot >= Counts.x - first)
        {
            uint ignored; InterlockedOr(PageTable[Counts.z].flags, 8u, ignored);
            return;
        }
        // Root records are compact within the shared cross-frontend group prefix.
        const uint record_index = Options.z + first + slot;
        DrawRecord record;
        record.geometry_record = caster.draw.w; record.source_ref = caster.draw.z;
        record.instance_index = caster.draw.x; record.instance_generation = caster.draw.y;
        record.page_entry = Counts.z; record.layer = 2u; record.draw_group = group; record.reserved = 0u;
        DrawRecords[record_index] = record;
        if (CommandSegments.Load(segment_offset + 24u) != 0u)
            MeshCommands.Store4(record_index * 16u,
                uint4(0x80000000u | record_index, CommandSegments.Load(segment_offset + 20u), 1u, 1u));
        return;
    }
    if (ClearEntry == 2u && tid.x < Counts.z)
    {
        const uint entry = tid.x;
        const PageEntry page = PageTable[entry];
        // Clear accepted pages even when they have no caster draws so stale
        // texels from prior occupants cannot survive. Rejected pages are left
        // untouched and remain unpublished.
        if (page.physical != 0xffffffffu && (page.flags & 1u) != 0u &&
            (page.flags & 8u) == 0u)
        {
            // Like UE's cached dynamic layer: a valid page with no dynamic
            // casters now or last frame keeps its dynamic tile (= static seed).
            uint dynamic_draws = 0u;
            for (uint segment = Frame.w / 2u; segment < Frame.w; ++segment)
                dynamic_draws += PageDrawCounts.Load(PageDrawCountOffset(entry, segment));
            const uint state = Residents[page.physical].state;
            const bool reseed_dynamic = (page.flags & 2u) != 0u || dynamic_draws != 0u ||
                (state & ResidentDynamicOccupied) != 0u;
            Residents[page.physical].state = (state & ~ResidentDynamicOccupied) |
                (dynamic_draws != 0u ? ResidentDynamicOccupied : 0u);
            for (uint layer = 0u; layer < 2u; ++layer)
            {
                if (layer == 0u && (page.flags & 2u) == 0u) continue;
                if (layer == 1u && !reseed_dynamic) continue;
                const uint slot = WaveCounterSlot((Frame.w + layer) * 4u);
                const uint offset = (layer * Counts.w + slot) * 20u;
                ClearCommands.Store(offset, entry);
                ClearCommands.Store4(offset + 4u, uint4(3u, 1u, 0u, 0u));
            }
        }
    }
    if (tid.x < Counts.x) CullCasterCandidates(tid.x);
}
bool PageDepthComplete(uint index)
{
    return PageTable[index].physical != 0xffffffffu && (PageTable[index].flags & 9u) == 1u;
}
[numthreads(64, 1, 1)]
void PublishCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= Counts.z) return;
    PageEntry page = PageTable[tid.x];
    const bool ready = page.physical != 0xffffffffu && (page.flags & 9u) == 1u;
    if (!ready && (RootOptions.w == 0u || page.level != 0u)) return;
    // Both bank passes precede publication through graph dependencies. An
    // overflowed static page never upgrades its persistent cache validity.
    uint publication = ready ? 1u : 0u;
    if (RootOptions.w != 0u)
    {
        // Keep the coverage boundary on both sides, including tile corners.
        const int2 offsets[8] = {int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1),
            int2(-1, -1), int2(1, -1), int2(-1, 1), int2(1, 1)};
        [unroll] for (uint i = 0u; i < 8u; ++i)
        {
            const uint neighbor = EntryForKey(int2(page.x, page.y) + offsets[i], page.level);
            if (neighbor != 0xffffffffu && PageDepthComplete(neighbor) != ready)
                publication |= 2u << i;
        }
    }
    PageTable[tid.x].publication = publication;
    if (ready && (page.flags & 2u))
        Residents[page.physical].state =
            (Residents[page.physical].state & ~ResidentKindMask) | ResidentValid;
}
struct ClearOutput { float4 position : SV_Position; float4 clip_distance : SV_ClipDistance0; };
ClearOutput ClearVS(uint vertex : SV_VertexID)
{
    const PageEntry page = ClearPageTable[ClearEntry];
    const float2 corner = vertex == 0u ? float2(0, 0) : vertex == 1u ? float2(2, 0) : float2(0, 2);
    const float2 origin = float2(page.physical % uint(Bank.z), page.physical / uint(Bank.z)) * 132.0;
    const float2 pixel = origin + corner * 132.0;
    ClearOutput output;
    output.position = float4(pixel / Bank.xy * float2(2, -2) + float2(-1, 1), 0, 1);
    output.clip_distance = float4(corner, 1.0 - corner);
    return output;
}
float ClearPS() : SV_Depth { return 0.0; }

float SeedPS(ClearOutput input) : SV_Depth
{
    const PageEntry page=ClearPageTable[ClearEntry];
    if(BakedDepth.z==0.0 || page.level!=2u) return 0.0;
    const int2 cell=int2(page.x,page.y)-BakedDirectory.xy;
    if(any(cell<0) || any(cell>=BakedDirectory.zw)) return 0.0;
    const uint offset=BakedPages.Load(uint(cell.y*BakedDirectory.z+cell.x)*4u);
    if(offset==0u) return 0.0;
    const uint2 origin=uint2(page.physical%uint(Bank.z),page.physical/uint(Bank.z))*132u;
    const uint2 texel=uint2(input.position.xy)-origin;
    const float value=asfloat(BakedPages.Load(offset+(texel.y*132u+texel.x)*4u));
    if(value==0.0) return 0.0;
    const float world_z=BakedDepth.y-value*(BakedDepth.y-BakedDepth.x);
    return 1.0-(world_z-Depth.x)*Depth.y;
}

float DynamicSeedPS(ClearOutput input) : SV_Depth
{
    // Dynamic depth starts from cached static texels; GREATER raster completes their max.
    return CachedStaticDepth.Load(int3(int2(input.position.xy), 0));
}
