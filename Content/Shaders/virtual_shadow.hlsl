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
static const uint ResidentKindMask = 3u, ResidentDynamicOccupied = 4u;
struct Caster
{
    float4 current_bounds, previous_bounds;
    uint4 draw; // instance, generation, source ref, canonical geometry record
    uint4 properties;
};
struct Receiver { float4 minimum, maximum; };
struct DrawRecord
{
    uint geometry_record, source_ref, instance_index, instance_generation;
    uint page_entry, layer, draw_group, view;
};
HS_VSM_DECLARE_COMPUTE_BINDINGS
groupshared uint AdmissionFirstFailure, AdmissionImpossible;
groupshared uint ResMissMask[256];
groupshared uint ResMissPrefix[256];
groupshared uint ResFreeBits[64];
groupshared uint ResFreePrefix[64];
groupshared uint ResMissEntry[2048];
groupshared uint ResFreeSlot[2048];
groupshared uint ResTotalMissing, ResTotalFree;

static const uint PageStaticCurrent = HS_VSM_PAGE_REQUESTED | HS_VSM_PAGE_DYNAMIC_REDRAW;
static const uint PageFullRedraw = PageStaticCurrent | HS_VSM_PAGE_STATIC_REDRAW;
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
    const uint level_words = Frame.z / HS_VSM_LEVELS;
    return (HS_VSM_LEVELS - 1u - rank / level_words) * level_words + rank % level_words;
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
// Requests holds two bitsets of Frame.z words: every requested page, then the
// pages that also take dynamic casters. Coarse world-volume receivers set only
// the first (UE NonNanite.IncludeInCoarsePages=0).
uint DynamicRequestWord(uint word) { return Frame.z + word; }
// Cache the common 36-word maps without reserving shared memory for every supported profile.
groupshared uint FeedbackRequests[128];
void BeginFeedbackRequests(uint lane)
{
    FeedbackRequests[lane] = 0u;
    FeedbackRequests[64u + lane] = 0u;
    GroupMemoryBarrierWithGroupSync();
}
void RequestBits(uint word, uint mask, bool dynamic)
{
    uint ignored;
    if (word < 64u)
    {
        InterlockedOr(FeedbackRequests[word], mask, ignored);
        if (dynamic) InterlockedOr(FeedbackRequests[64u + word], mask, ignored);
    }
    else
    {
        Requests.InterlockedOr(word * 4u, mask, ignored);
        if (dynamic) Requests.InterlockedOr(DynamicRequestWord(word) * 4u, mask, ignored);
    }
}
void WaveRequest(uint entry)
{
    if (entry != 0xffffffffu) RequestBits(entry >> 5u, 1u << (entry & 31u), true);
}
void FlushFeedbackRequests(uint lane)
{
    GroupMemoryBarrierWithGroupSync();
    uint ignored;
    const uint mask = FeedbackRequests[lane], dynamic_mask = FeedbackRequests[64u + lane];
    if (mask != 0u) Requests.InterlockedOr(lane * 4u, mask, ignored);
    if (dynamic_mask != 0u) Requests.InterlockedOr(DynamicRequestWord(lane) * 4u, dynamic_mask, ignored);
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
bool LevelTakesRadius(float radius, uint level) { return radius >= Clipmaps[level].y; }
bool CasterSphereInPage(float4 sphere, float min_radius, float2 page_x, float2 page_y)
{
    if (sphere.w < min_radius) return false;
    const float3 light = LightPosition(sphere.xyz);
    const float padded_radius = sphere.w + CasterProjectionPad(sphere);
    return light.x + padded_radius >= page_x.x && light.y + padded_radius >= page_y.x &&
        light.x - padded_radius <= page_x.y && light.y - padded_radius <= page_y.y &&
        light.z + padded_radius >= Depth.x && light.z - padded_radius <= Depth.x + Depth.w;
}
bool CasterDrawsInPage(float4 sphere, ResidentPage page)
{
    const float page_side = Clipmaps[page.level].x, guard = Clipmaps[page.level].y * 2.0;
    return CasterSphereInPage(sphere, Clipmaps[page.level].y,
        PageAxisBounds(page.key.x, page_side, guard), PageAxisBounds(page.key.y, page_side, guard));
}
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
    if (id < 2u * Frame.z) Requests.Store(id * 4u, 0u);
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
        [unroll] for (uint level = 0; level < HS_VSM_LEVELS; ++level)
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
    BeginFeedbackRequests(lane);
    uint fine_request = 0xffffffffu, blend_request = 0xffffffffu;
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
                float coarser_weight;
                const uint level = HsVirtualShadowLevel(length(light.xy - Selection.xy), Selection.z, coarser_weight);
                fine_request = EntryForKey(int2(floor(light.xy / Clipmaps[level].x)), level);
                if (coarser_weight > 0.0)
                    blend_request = EntryForKey(int2(floor(light.xy / Clipmaps[level + 1u].x)), level + 1u);
            }
        }
    }
    WaveRequest(fine_request);
    WaveRequest(blend_request);
    // One GPU thread per transparent/volumetric AABB, independent of opaque HZB.
    const uint receiver = tid.y * ((Limits.z + 7u) & ~7u) + tid.x;
    if (receiver < Counts.y)
    {
        const Receiver box = Receivers[receiver];
        const float2 x_bounds = ReceiverAxisBounds(box, LightRight.xyz);
        const float2 y_bounds = ReceiverAxisBounds(box, LightUp.xyz);
        const float2 lower = float2(x_bounds.x, y_bounds.x), upper = float2(x_bounds.y, y_bounds.y);
        const float2 far_offset = max(abs(lower - Selection.xy), abs(upper - Selection.xy));
        float coarser_weight;
        const uint level = HsVirtualShadowLevel(length(far_offset), Selection.z, coarser_weight);
        const int2 first = max(int2(floor(lower / Clipmaps[level].x)), Windows[level].xy);
        const int2 last = min(int2(floor(upper / Clipmaps[level].x)), Windows[level].xy + Windows[level].z - 1);
        if (first.x <= last.x) for (int y = first.y; y <= last.y; ++y)
        {
            const int row = Windows[level].w + (y - Windows[level].y) * Windows[level].z;
            const uint begin = uint(row + (first.x - Windows[level].x));
            const uint end = begin + uint(last.x - first.x);
            for (uint word = begin >> 5u; word <= (end >> 5u); ++word)
                RequestBits(word, PageWordMask(word, begin, end), box.maximum.w != 0.0);
        }
    }
    FlushFeedbackRequests(lane);
}
[numthreads(64, 1, 1)]
void ResidentCS(uint3 tid : SV_DispatchThreadID)
{
    // Reconnect invalidates physical pages in parallel and reconnects their
    // absolute keys to the new window. Unique physical ownership means the
    // frame-table mapping has exactly one writer for each resident key.
    if (Phase == HS_VSM_RESIDENT_RECONNECT)
    {
        const uint p = tid.x;
        if (p >= Counts.w) return;
        ResidentPage resident = Residents[p];
        const uint kind = resident.state & ResidentKindMask;
        if (kind == ResidentEmpty) return;
        if (kind == ResidentValid && Limits.x < Counts.x)
        {
            const float page_side = Clipmaps[resident.level].x;
            const float min_radius = Clipmaps[resident.level].y;
            const float guard = min_radius * 2.0;
            const float2 page_x = PageAxisBounds(resident.key.x, page_side, guard);
            const float2 page_y = PageAxisBounds(resident.key.y, page_side, guard);
            for (uint c = Limits.x; c < Counts.x; c = Casters[c].properties.w)
            {
                const uint f = Casters[c].properties.x;
                if ((f & HS_VSM_CASTER_FINEST_LEVEL_ONLY) != 0u && resident.level != 0u) continue;
                if (((f & HS_VSM_CASTER_PRESENT) != 0u && CasterSphereInPage(Casters[c].current_bounds, min_radius, page_x, page_y)) ||
                    ((f & HS_VSM_CASTER_PREVIOUS_PRESENT) != 0u && CasterSphereInPage(Casters[c].previous_bounds, min_radius, page_x, page_y)))
                {
                    resident.state = (resident.state & ~ResidentKindMask) | ResidentDirty;
                    Residents[p].state = resident.state;
                    break;
                }
            }
        }
        const uint entry = EntryForKey(resident.key, resident.level);
        if (entry != 0xffffffffu)
        {
            PageTable[entry].physical = p;
            if (Requested(entry))
                PageTable[entry].flags = (resident.state & ResidentKindMask) == ResidentValid ? PageStaticCurrent : PageFullRedraw;
        }
        return;
    }
    // The UAV boundary between phases completes invalidation/mapping.
    if (Options.y == 0u) return;
    if (Frame.z <= 256u && Counts.w <= 2048u)
    {
        const uint lane = tid.x;
        if (lane == 0u) { ResTotalMissing = 0u; ResTotalFree = 0u; }
        GroupMemoryBarrierWithGroupSync();
        for (uint rank = lane; rank < Frame.z; rank += 64u)
        {
            const uint word = RequestWord(rank);
            uint mask = Requests.Load(word * 4u);
            uint missing = 0u;
            while (mask != 0u)
            {
                const uint bit = uint(firstbitlow(mask));
                mask &= mask - 1u;
                const uint entry = word * 32u + bit;
                if (entry < Counts.z && PageTable[entry].physical == 0xffffffffu)
                    missing |= 1u << bit;
            }
            ResMissMask[rank] = missing;
            if (missing != 0u)
            {
                uint ignored;
                InterlockedAdd(ResTotalMissing, countbits(missing), ignored);
            }
        }
        GroupMemoryBarrierWithGroupSync();
        if (ResTotalMissing == 0u) return;
        const uint free_words = (Counts.w + 31u) >> 5u;
        for (uint w = lane; w < free_words; w += 64u) ResFreeBits[w] = 0u;
        GroupMemoryBarrierWithGroupSync();
        for (uint p = lane; p < Counts.w; p += 64u)
        {
            const ResidentPage old = Residents[p];
            const uint old_entry = (old.state & ResidentKindMask) == ResidentEmpty ? 0xffffffffu : EntryForKey(old.key, old.level);
            if (!Requested(old_entry))
            {
                uint ignored;
                InterlockedOr(ResFreeBits[p >> 5u], 1u << (p & 31u), ignored);
            }
        }
        GroupMemoryBarrierWithGroupSync();
        if (lane == 0u)
        {
            uint miss_sum = 0u;
            for (uint rank = 0u; rank < Frame.z; ++rank)
            {
                ResMissPrefix[rank] = miss_sum;
                miss_sum += countbits(ResMissMask[rank]);
            }
        }
        else if (lane == 1u)
        {
            uint free_sum = 0u;
            for (uint w = 0u; w < free_words; ++w)
            {
                ResFreePrefix[w] = free_sum;
                free_sum += countbits(ResFreeBits[w]);
            }
            ResTotalFree = free_sum;
        }
        GroupMemoryBarrierWithGroupSync();
        const uint alloc_count = min(ResTotalMissing, ResTotalFree);
        if (alloc_count == 0u) return;
        for (uint rank = lane; rank < Frame.z; rank += 64u)
        {
            const uint base = ResMissPrefix[rank];
            if (base >= alloc_count) continue;
            const uint word = RequestWord(rank);
            uint mask = ResMissMask[rank];
            uint k = 0u;
            while (mask != 0u && base + k < alloc_count)
            {
                const uint bit = uint(firstbitlow(mask));
                mask &= mask - 1u;
                ResMissEntry[base + k] = word * 32u + bit;
                ++k;
            }
        }
        for (uint w = lane; w < free_words; w += 64u)
        {
            const uint base = ResFreePrefix[w];
            if (base >= alloc_count) continue;
            uint mask = ResFreeBits[w];
            uint k = 0u;
            while (mask != 0u && base + k < alloc_count)
            {
                const uint bit = uint(firstbitlow(mask));
                mask &= mask - 1u;
                ResFreeSlot[base + k] = w * 32u + bit;
                ++k;
            }
        }
        GroupMemoryBarrierWithGroupSync();
        for (uint i = lane; i < alloc_count; i += 64u)
        {
            const uint entry = ResMissEntry[i];
            const uint slot = ResFreeSlot[i];
            const ResidentPage old = Residents[slot];
            const uint old_entry = (old.state & ResidentKindMask) == ResidentEmpty ? 0xffffffffu : EntryForKey(old.key, old.level);
            if (old_entry != 0xffffffffu)
            {
                PageTable[old_entry].physical = 0xffffffffu;
                PageTable[old_entry].flags = 0u;
            }
            const PageEntry page = PageTable[entry];
            ResidentPage fresh = {int2(page.x, page.y), page.level, ResidentDirty};
            Residents[slot] = fresh;
            PageTable[entry].physical = slot;
            PageTable[entry].flags = PageFullRedraw;
        }
        return;
    }
    if (tid.x != 0u) return;
    uint free_cursor = 0u;
    // Preserve ascending entry/allocation order on the fallback path too.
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
                if (!Requested(old_entry))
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
            PageTable[entry].flags = PageFullRedraw;
        }
    }
}
uint WaveCounterSlot(uint address)
{
    uint slot;
    CommandCounts.InterlockedAdd(address, 1u, slot);
    return slot;
}
void WaveCommandCountMax(uint address, uint value)
{
    uint ignored;
    IndexedCommands.InterlockedMax(address, value, ignored);
}
bool PageTakesCaster(uint entry, Caster caster, uint layer)
{
    const PageEntry page = PageTable[entry];
    if (page.physical == 0xffffffffu || (page.flags & HS_VSM_PAGE_REQUESTED) == 0u) return false;
    if (Phase == HS_VSM_CULL_EMIT && (page.flags & HS_VSM_PAGE_OVERFLOW) != 0u) return false;
    return layer != 0u || (page.flags & HS_VSM_PAGE_STATIC_REDRAW) != 0u;
}
void EmitDraw(uint entry, Caster caster, uint layer, uint segment, uint level)
{
    // Admission completes globally before scatter. Rejected pages emit no
    // commands, so every remaining page fits completely in every segment.
    uint slot;
    CommandCounts.InterlockedAdd(segment * 4u, 1u, slot);
    const uint segment_offset = segment * 32u;
    const uint first = CommandSegments.Load(segment_offset);
    const uint capacity = CommandSegments.Load(segment_offset + 4u);
    if (slot >= capacity || first >= Options.z || slot >= Options.z - first)
    {
        // Unreachable when the shared candidate predicate matches the counts.
        uint ignored;
        InterlockedOr(PageTable[entry].flags, HS_VSM_PAGE_OVERFLOW, ignored);
        return;
    }
    const uint record_index = first + slot;
    DrawRecord record;
    record.geometry_record = caster.draw.w; record.source_ref = caster.draw.z;
    record.instance_index = caster.draw.x; record.instance_generation = caster.draw.y;
    record.page_entry = entry; record.layer = layer; record.draw_group = caster.properties.y; record.view = level;
    DrawRecords[record_index] = record;
    if (CommandSegments.Load(segment_offset + 24u) == 0u)
        WaveCommandCountMax(first * 24u + 8u, slot + 1u);
    else MeshCommands.Store4(record_index * 16u,
        uint4(0x80000000u | record_index, CommandSegments.Load(segment_offset + 20u), 1u, 1u));
}
void CullPageCaster(uint entry, Caster caster, uint layer, uint segment)
{
    if (!PageTakesCaster(entry, caster, layer)) return;
    if (Phase == HS_VSM_CULL_COUNT)
    {
        uint ignored;
        PageDrawCounts.InterlockedAdd(PageDrawCountOffset(entry, segment), 1u, ignored);
        return;
    }
    EmitDraw(entry, caster, layer, segment, 0u);
}
bool CasterSways(Caster caster)
{
    const uint flags = caster.properties.x;
    const float2 offset = caster.current_bounds.xz - Sway.xy;
    const float radius = (flags & HS_VSM_CASTER_GRASS) != 0u ? Sway.w : Sway.z;
    return (flags & HS_VSM_CASTER_WIND) != 0u && dot(offset, offset) < radius * radius;
}
void CullCasterCandidates(uint caster_index)
{
    const Caster caster = Casters[caster_index];
    if ((caster.properties.x & HS_VSM_CASTER_PRESENT) == 0u || caster.current_bounds.w < 0.0) return;
    const float3 light = LightPosition(caster.current_bounds.xyz);
    const float radius = caster.current_bounds.w;
    // Round outward for the light basis, world projection and page edge arithmetic.
    const float projection_pad = CasterProjectionPad(caster.current_bounds);
    const float padded_radius = radius + projection_pad;
    if (!(light.z + padded_radius >= Depth.x && light.z - padded_radius <= Depth.x + Depth.w)) return;
    const bool sways = CasterSways(caster);
    float2 span = padded_radius.xx;
    const uint packed = caster.properties.z;
    if (packed != 0u)
    {
        const float3 extent = float3(uint3(packed, packed >> 10u, packed >> 20u) & 1023u) * (radius / 1023.0);
        span = min(span, float2(dot(abs(LightRight.xyz), extent), dot(abs(LightUp.xyz), extent)) + projection_pad);
    }
    [unroll] for (uint level = 0u; level < HS_VSM_LEVELS; ++level)
    {
        if (!LevelTakesRadius(radius, level)) continue;
        const uint layer = (caster.properties.x & HS_VSM_CASTER_STATIC) != 0u && !(level == 0u && sways) ? 0u : 1u;
        const uint segment = layer * (Frame.w / 2u) + caster.properties.y;
        const bool level_draw = layer == 1u && Phase == HS_VSM_CULL_EMIT;
        const int side = Windows[level].z;
        const float page_side = Clipmaps[level].x, guard = Clipmaps[level].y * 2.0;
        int first_x, last_x, first_y, last_y;
        if (!CandidateAxisRange(light.x - span.x, light.x + span.x, Windows[level].x,
            side, page_side, guard, first_x, last_x) ||
            !CandidateAxisRange(light.y - span.y, light.y + span.y, Windows[level].y,
            side, page_side, guard, first_y, last_y)) continue;
        uint level_entry = 0xffffffffu;
        for (int y = first_y; y <= last_y && level_entry == 0xffffffffu; ++y)
        {
            const float2 row = PageAxisBounds(Windows[level].y + y, page_side, guard);
            const float dy = max(max(row.x - light.y, light.y - row.y), 0.0);
            const uint first_entry = uint(Windows[level].w + y * side + first_x);
            const uint last_entry = uint(Windows[level].w + y * side + last_x);
            const uint first_word = first_entry >> 5u, last_word = last_entry >> 5u;
            for (uint word = first_word; word <= last_word; ++word)
            {
                uint mask = Requests.Load((layer == 0u ? word : DynamicRequestWord(word)) * 4u) &
                    PageWordMask(word, first_entry, last_entry);
                while (mask != 0u)
                {
                    const uint entry = PopRequestedEntry(word, mask);
                    const int x = Windows[level].x + first_x + int(entry - first_entry);
                    const float2 column = PageAxisBounds(x, page_side, guard);
                    const float dx = max(max(column.x - light.x, light.x - column.y), 0.0);
                    if (dx * dx + dy * dy > padded_radius * padded_radius) continue;
                    if (!level_draw) CullPageCaster(entry, caster, layer, segment);
                    else if (PageTakesCaster(entry, caster, layer)) { level_entry = entry; break; }
                }
                if (level_entry != 0xffffffffu) break;
            }
        }
        if (level_entry != 0xffffffffu) EmitDraw(level_entry, caster, layer, segment, level);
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
                    PageTable[first_entry + segment].flags |= HS_VSM_PAGE_OVERFLOW;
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
    if (Phase == HS_VSM_CULL_EMIT && tid.x < Counts.z)
    {
        const uint entry = tid.x;
        const PageEntry page = PageTable[entry];
        // Clear accepted pages even when they have no caster draws so stale
        // texels from prior occupants cannot survive. Rejected pages are left
        // untouched and remain unpublished.
        if (page.physical != 0xffffffffu && (page.flags & HS_VSM_PAGE_REQUESTED) != 0u &&
            (page.flags & HS_VSM_PAGE_OVERFLOW) == 0u)
        {
            uint dynamic_draws = 0u;
            for (uint segment = Frame.w / 2u; segment < Frame.w; ++segment)
                dynamic_draws += PageDrawCounts.Load(PageDrawCountOffset(entry, segment));
            const uint state = Residents[page.physical].state;
            const bool reseed_dynamic = (page.flags & HS_VSM_PAGE_STATIC_REDRAW) != 0u || dynamic_draws != 0u ||
                (state & ResidentDynamicOccupied) != 0u;
            Residents[page.physical].state = (state & ~ResidentDynamicOccupied) |
                (dynamic_draws != 0u ? ResidentDynamicOccupied : 0u);
            uint ignored;
            if (dynamic_draws != 0u) InterlockedOr(PageTable[entry].flags, HS_VSM_PAGE_DYNAMIC_DRAWS, ignored);
            for (uint layer = 0u; layer < 2u; ++layer)
            {
                if (layer == 0u && (page.flags & HS_VSM_PAGE_STATIC_REDRAW) == 0u) continue;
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
[numthreads(64, 1, 1)]
void PublishCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= Counts.z) return;
    PageEntry page = PageTable[tid.x];
    // Both bank passes precede publication through graph dependencies. An
    // overflowed static page never upgrades its persistent cache validity.
    if (page.physical == 0xffffffffu || (page.flags & (HS_VSM_PAGE_REQUESTED | HS_VSM_PAGE_OVERFLOW)) != HS_VSM_PAGE_REQUESTED) return;
    PageTable[tid.x].publication = 1u;
    if (page.flags & HS_VSM_PAGE_STATIC_REDRAW)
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

void DynamicSeedPS(ClearOutput input)
{
    const uint2 texel = uint2(input.position.xy);
    DynamicBank[texel] = asuint(CachedStaticDepth.Load(int3(texel, 0)));
}
