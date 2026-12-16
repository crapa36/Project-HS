#pragma once

#include <hs/core/types.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace hs
{
inline constexpr std::uint32_t kVirtualShadowLevels = 6;
inline constexpr std::uint32_t kVirtualShadowGuard = 2;
inline constexpr float kVirtualShadowFinestExtentFraction = 0.25f;
inline constexpr float kVirtualShadowReachMargin = 1.5f;
[[nodiscard]] inline std::array<float,kVirtualShadowLevels> VirtualShadowClipmapExtents(float distance, float far_plane) noexcept
{
    std::array<float,kVirtualShadowLevels> extents{};
    extents[0] = distance * kVirtualShadowFinestExtentFraction;
    for (std::uint32_t level = 1; level + 1 < kVirtualShadowLevels; ++level) extents[level] = extents[level - 1] * 2.0f;
    const float reach = far_plane > distance ? far_plane : distance;
    const float coverage = std::exp2(std::ceil(std::log2(reach * kVirtualShadowReachMargin)));
    const float previous = extents[kVirtualShadowLevels - 2];
    extents.back() = coverage > previous ? coverage : previous * 2.0f;
    return extents;
}
struct ShadowSurfaceReceiver { Float4 minimum{},maximum{}; };
[[nodiscard]] inline std::optional<ShadowSurfaceReceiver> TransformShadowSurfaceBounds(
    const std::array<double,3> &lo,const std::array<double,3> &hi,Float3 scale,Float3 center,double yaw,double wind)
{
    const double x0=lo[0]*scale.x,x1=hi[0]*scale.x;
    const double y0=lo[1]*scale.y,y1=hi[1]*scale.y;
    const double z0=lo[2]*scale.z,z1=hi[2]*scale.z;
    const double xlo=std::min(x0,x1),xhi=std::max(x0,x1);
    const double ylo=std::min(y0,y1),yhi=std::max(y0,y1);
    const double zlo=std::min(z0,z1),zhi=std::max(z0,z1);
    const double c=std::cos(yaw),s=std::sin(yaw);
    const std::array<double,3> low{
        double(center.x)+c*(c<0?xhi:xlo)+s*(s<0?zhi:zlo),
        double(center.y)+ylo,
        double(center.z)-s*(s>0?xhi:xlo)+c*(c<0?zhi:zlo)};
    const std::array<double,3> high{
        double(center.x)+c*(c<0?xlo:xhi)+s*(s<0?zlo:zhi),
        double(center.y)+yhi,
        double(center.z)-s*(s>0?xlo:xhi)+c*(c<0?zlo:zhi)};
    const std::array<double,3> magnitude{
        std::abs(double(center.x))+std::max(std::abs(xlo),std::abs(xhi))+std::max(std::abs(zlo),std::abs(zhi)),
        std::abs(double(center.y))+std::max(std::abs(ylo),std::abs(yhi)),
        std::abs(double(center.z))+std::max(std::abs(xlo),std::abs(xhi))+std::max(std::abs(zlo),std::abs(zhi))};
    std::array<float,3> minimum{},maximum{};
    constexpr double float_max=std::numeric_limits<float>::max();
    for(std::size_t axis=0;axis<3;++axis)
    {
        const double pad=wind+magnitude[axis]*0x1p-18+1.e-5;
        const double expanded_low=low[axis]-pad,expanded_high=high[axis]+pad;
        if(!std::isfinite(expanded_low)||!std::isfinite(expanded_high)||
           expanded_low<=-float_max||expanded_high>=float_max)return {};
        minimum[axis]=std::nextafter(float(expanded_low),-std::numeric_limits<float>::max());
        maximum[axis]=std::nextafter(float(expanded_high),std::numeric_limits<float>::max());
    }
    return ShadowSurfaceReceiver{{minimum[0],minimum[1],minimum[2],0.0f},
                                 {maximum[0],maximum[1],maximum[2],1.0f}};
}
struct ShadowSurfaceReceiverRange
{
    std::span<const ShadowSurfaceReceiver> stable,dynamic,stable_aggregate;
};
struct ShadowCommandSegment { std::uint32_t first{},capacity{}; };
static_assert(sizeof(ShadowCommandSegment)==8);
inline constexpr std::uint32_t kVirtualShadowMaxDrawGroups=128;
struct ShadowCommandDemand
{
    std::array<std::uint64_t,kVirtualShadowMaxDrawGroups*2> weights{};
};
inline void PlanShadowCommandSegments(std::uint32_t capacity, const ShadowCommandDemand &demand,
    std::span<ShadowCommandSegment> segments)
{
    auto partition = [&](std::size_t begin, std::size_t end, std::uint32_t budget, std::uint64_t sum, bool equal) {
        std::uint32_t allocated{};
        if (budget == 0 || begin >= end)
        {
            for (std::size_t i = begin; i < end; ++i) segments[i].capacity = 0;
            return allocated;
        }
        const std::uint64_t denom = equal ? (end - begin) : sum;
        for (std::size_t i = begin; i < end; ++i)
        {
            const std::uint64_t weight = equal ? 1u : demand.weights[i];
            segments[i].capacity = denom ? static_cast<std::uint32_t>(std::uint64_t(budget) * weight / denom) : 0u;
            allocated += segments[i].capacity;
        }
        auto left = budget - allocated;
        for (std::size_t i = begin; i < end && left; ++i)
        {
            if (equal || demand.weights[i]) { ++segments[i].capacity; ++allocated; --left; }
        }
        return allocated;
    };
    const std::size_t count = segments.size(), half = count / 2;
    std::uint64_t static_sum{}, dynamic_sum{};
    for (std::size_t i = 0; i < half; ++i) static_sum += demand.weights[i];
    for (std::size_t i = half; i < count; ++i) dynamic_sum += demand.weights[i];
    const std::uint64_t weight_sum = static_sum + dynamic_sum;
    if (weight_sum == 0 || weight_sum <= capacity)
    {
        partition(0, count, capacity, weight_sum, weight_sum == 0);
    }
    else
    {
        const std::uint32_t dyn_budget = static_sum == 0 ? capacity
            : static_cast<std::uint32_t>(std::min<std::uint64_t>(capacity / 2, dynamic_sum));
        const std::uint32_t dyn_used = partition(half, count, dyn_budget, dynamic_sum, false);
        partition(0, half, capacity - dyn_used, static_sum, false);
    }
    std::uint32_t first{};
    for (auto &segment : segments)
    {
        segment.first = first;
        first += segment.capacity;
    }
}
[[nodiscard]] inline std::optional<Float4> ShadowSurfaceCasterSphere(
    const ShadowSurfaceReceiver &surface, std::uint32_t &packed_half_extents)
{
    const std::array<double,3> lo{surface.minimum.x,surface.minimum.y,surface.minimum.z};
    const std::array<double,3> hi{surface.maximum.x,surface.maximum.y,surface.maximum.z};
    std::array<float,3> center{};
    std::array<double,3> extent{};
    double squared{};
    for(unsigned axis=0;axis<3;++axis)
    {
        if(!std::isfinite(lo[axis])||!std::isfinite(hi[axis])||lo[axis]>hi[axis])return {};
        center[axis]=float((lo[axis]+hi[axis])*.5);
        extent[axis]=std::max(std::abs(lo[axis]-center[axis]),std::abs(hi[axis]-center[axis]));
        squared+=extent[axis]*extent[axis];
    }
    const double radius=std::sqrt(squared);
    if(!std::isfinite(radius)||radius>=std::numeric_limits<float>::max())return {};
    const float outward_radius = std::nextafter(float(radius), std::numeric_limits<float>::max());
    packed_half_extents = 0;
    for (unsigned axis = 0; axis < 3; ++axis)
    {
        const auto quantized = static_cast<std::uint32_t>(std::ceil(1023.0 * extent[axis] / outward_radius));
        packed_half_extents |= quantized << (10u * axis);
    }
    return Float4{center[0],center[1],center[2],outward_radius};
}

struct ShadowDemandWindow
{
    std::int32_t x{},y{},side{};
    double page_size{},guard{};
    bool operator==(const ShadowDemandWindow &) const = default;
};
struct ShadowDemandFacts
{
    Float4 right{}, up{};
    std::array<ShadowDemandWindow,kVirtualShadowLevels> live_windows{};
    std::uint32_t draw_group_count{};
};
[[nodiscard]] inline std::pair<double,double> ShadowProjectCoordinate(const auto &p,Float4 axis)
{
    const double value=double(p.x)*axis.x+double(p.y)*axis.y+double(p.z)*axis.z;
    const double error=(std::abs(double(p.x)*axis.x)+std::abs(double(p.y)*axis.y)+std::abs(double(p.z)*axis.z))*0x1p-20+1.e-5;
    return {value,error};
}
struct ShadowDemandSpan { double first{},end{}; };
[[nodiscard]] inline ShadowDemandSpan ShadowDemandCells(double center,double error,double radius,const ShadowDemandWindow &window)
{
    const double reach=radius+error+window.guard;
    return {std::ceil((center-reach)/window.page_size)-1,std::floor((center+reach)/window.page_size)+1};
}
[[nodiscard]] inline double ShadowDemandRadius(float w) { return double(w)*(1.0+0x1p-20)+1.e-5; }
template<typename Caster>
void AddShadowCommandDemand(const ShadowDemandFacts &f,const ShadowDemandWindow &window,const Caster &caster,
    bool is_static,ShadowCommandDemand &result)
{
    const auto &bounds=caster.current_bounds;
    const double texel_size=window.guard/kVirtualShadowGuard;
    if(!caster.present||bounds.w<texel_size)return;
    const auto [x,ex]=ShadowProjectCoordinate(bounds,f.right);
    const double radius=ShadowDemandRadius(bounds.w);
    const auto cells=[&](double center,double error,std::int32_t origin)
    {
        const auto span=ShadowDemandCells(center,error,radius,window);
        const double first=std::max(double(origin),span.first);
        const double end=std::min(double(origin)+window.side,span.end);
        return static_cast<std::uint64_t>(std::max(0.0,end-first));
    };
    const auto columns=cells(x,ex,window.x);
    if(!columns)return;
    const auto [y,ey]=ShadowProjectCoordinate(bounds,f.up);
    result.weights[(is_static?0:f.draw_group_count)+caster.draw_group]+=columns*cells(y,ey,window.y);
}
[[nodiscard]] inline std::int32_t ShadowDemandStep(std::int32_t side) noexcept { return side/4; }
[[nodiscard]] inline ShadowDemandWindow AlignShadowDemandWindow(ShadowDemandWindow window) noexcept
{
    const auto step=ShadowDemandStep(window.side);
    const auto align=[step](std::int32_t origin) { return origin-((origin%step)+step)%step; };
    window.x=align(window.x);window.y=align(window.y);window.side+=step;
    return window;
}
// Page-cell coverage of fixed casters summed per aligned step block. Aligned
// windows are whole blocks, so their demand is a block sum instead of a rescan.
struct ShadowDemandBlocks
{
    std::int32_t side{};
    double page_size{},guard{};
    std::int64_t x{},y{},width{},height{};
    std::uint32_t segments{};
    std::vector<std::uint64_t> counts;
    [[nodiscard]] bool Matches(const ShadowDemandWindow &live) const noexcept
    { return side==live.side&&page_size==live.page_size&&guard==live.guard; }
};
template<typename Caster>
void BuildShadowDemandBlocks(const ShadowDemandFacts &f,std::span<const Caster> casters,const auto &is_static,
    std::array<ShadowDemandBlocks,kVirtualShadowLevels> &levels)
{
    std::array<bool,kVirtualShadowLevels> stale{};
    bool any{};
    for(std::size_t level=0;level<kVirtualShadowLevels;++level) any|=stale[level]=!levels[level].Matches(f.live_windows[level]);
    if(!any)return;
    double x0=std::numeric_limits<double>::infinity(),x1=-x0,y0=x0,y1=-x0;
    for(const auto &caster:casters)
    {
        if(!caster.present)continue;
        const double radius=ShadowDemandRadius(caster.current_bounds.w);
        const auto [x,ex]=ShadowProjectCoordinate(caster.current_bounds,f.right);
        const auto [y,ey]=ShadowProjectCoordinate(caster.current_bounds,f.up);
        x0=std::min(x0,x-radius-ex);x1=std::max(x1,x+radius+ex);
        y0=std::min(y0,y-radius-ey);y1=std::max(y1,y+radius+ey);
    }
    const auto cell=[](double value) { return static_cast<std::int64_t>(std::clamp(value,double(INT32_MIN),double(INT32_MAX))); };
    const auto block=[](std::int64_t cell,std::int64_t step) { return cell>=0?cell/step:-((-cell+step-1)/step); };
    for(std::size_t level=0;level<kVirtualShadowLevels;++level)
    {
        if(!stale[level])continue;
        auto &blocks=levels[level];
        const auto &live=f.live_windows[level];
        const std::int64_t step=ShadowDemandStep(live.side);
        blocks.side=live.side;blocks.page_size=live.page_size;blocks.guard=live.guard;
        blocks.segments=f.draw_group_count*2;
        blocks.x=blocks.y=blocks.width=blocks.height=0;
        if(x0<=x1)
        {
            // One block of margin absorbs rounding between the aggregate and each caster span.
            blocks.x=block(cell(std::ceil((x0-live.guard)/live.page_size)-1),step)-1;
            blocks.y=block(cell(std::ceil((y0-live.guard)/live.page_size)-1),step)-1;
            blocks.width=block(cell(std::floor((x1+live.guard)/live.page_size)),step)+2-blocks.x;
            blocks.height=block(cell(std::floor((y1+live.guard)/live.page_size)),step)+2-blocks.y;
        }
        blocks.counts.assign(std::size_t(blocks.width*blocks.height)*blocks.segments,0);
    }
    for(const auto &caster:casters)
    {
        if(!caster.present)continue;
        const auto &bounds=caster.current_bounds;
        const double radius=ShadowDemandRadius(bounds.w);
        const auto [x,ex]=ShadowProjectCoordinate(bounds,f.right);
        const auto [y,ey]=ShadowProjectCoordinate(bounds,f.up);
        const auto segment=(is_static(caster)?0:f.draw_group_count)+caster.draw_group;
        for(std::size_t level=0;level<kVirtualShadowLevels;++level)
        {
            const auto &live=f.live_windows[level];
            if(!stale[level]||bounds.w<live.guard/kVirtualShadowGuard)continue;
            auto &blocks=levels[level];
            const std::int64_t step=ShadowDemandStep(live.side);
            const auto columns=ShadowDemandCells(x,ex,radius,live),rows=ShadowDemandCells(y,ey,radius,live);
            const std::int64_t cx0=cell(columns.first),cx1=cell(columns.end),cy0=cell(rows.first),cy1=cell(rows.end);
            for(auto v=block(cy0,step);v<=block(cy1-1,step);++v)
            {
                const auto height=std::min(cy1,(v+1)*step)-std::max(cy0,v*step);
                for(auto u=block(cx0,step);u<=block(cx1-1,step);++u)
                    blocks.counts[std::size_t(((v-blocks.y)*blocks.width+u-blocks.x)*blocks.segments+segment)]+=
                        std::uint64_t(height*(std::min(cx1,(u+1)*step)-std::max(cx0,u*step)));
            }
        }
    }
}
inline void AddShadowDemandBlocks(const ShadowDemandBlocks &blocks,const ShadowDemandWindow &aligned,
    std::uint32_t draw_group_count,ShadowCommandDemand &result)
{
    const std::int64_t step=ShadowDemandStep(blocks.side),groups=blocks.segments/2;
    const auto u0=std::max<std::int64_t>(aligned.x/step-blocks.x,0),u1=std::min<std::int64_t>((aligned.x+aligned.side)/step-blocks.x,blocks.width);
    const auto v0=std::max<std::int64_t>(aligned.y/step-blocks.y,0),v1=std::min<std::int64_t>((aligned.y+aligned.side)/step-blocks.y,blocks.height);
    for(auto v=v0;v<v1;++v)
        for(auto u=u0;u<u1;++u)
        {
            const auto *counts=&blocks.counts[std::size_t((v*blocks.width+u)*blocks.segments)];
            for(std::int64_t segment=0;segment<groups;++segment)
            {
                result.weights[segment]+=counts[segment];
                result.weights[draw_group_count+segment]+=counts[groups+segment];
            }
        }
}
}
