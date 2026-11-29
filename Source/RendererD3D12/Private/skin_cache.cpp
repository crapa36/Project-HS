#include "skin_cache.hpp"

#include <algorithm>
#include <cmath>

namespace hs
{

void SkinCache::BeginFrame(bool reset_history)
{
    Abort();
    preparing_ = true;
    reset_history_ = reset_history;
    active_count_ = 0;
}

SkinCacheSample SkinCache::Resolve(RenderSceneInstanceKey key,
                                   const RenderInstance &instance,
                                   const AnimationPoseRef *pose,
                                   float undeformed_radius)
{
    if (key.stable_id != 0) key.fallback_ordinal = 0;
    const auto pose_key = MakeRenderPoseKey(instance, pose);
    const auto clip = pose ? pose->clip : CharacterAnimationClip::Idle;
    const auto time = pose ? pose->normalized_time : 0.0f;

    SkinCacheSample sample;
    sample.current_pose = pose_key;
    sample.current_clip = clip;
    sample.current_time = time;
    sample.previous_pose = pose_key;
    sample.previous_clip = clip;
    sample.previous_time = time;
    const auto scale = std::max({std::abs(instance.scale.x), std::abs(instance.scale.y),
                                 std::abs(instance.scale.z)});
    sample.conservative_radius = std::max(undeformed_radius * scale, 0.001f);

    const auto content = MakeRenderContentKey(instance);
    const auto found = reset_history_ ? entries_.end() : entries_.find(key);
    if (found != entries_.end())
    {
        const auto &entry = found->second;
        sample.previous_pose = entry.pose;
        sample.previous_clip = entry.clip;
        sample.previous_time = entry.time;
        sample.history_valid =
            key.stable_id != 0 && entry.content == content;
    }
    const Entry value{pose_key, content, clip, time};
    if (const auto pending = pending_.find(key); pending != pending_.end())
        pending->second = value;
    else
    {
        if (!spare_nodes_.empty())
        {
            auto node = std::move(spare_nodes_.back());
            spare_nodes_.pop_back();
            node.key() = key;
            node.mapped() = value;
            pending_.insert(std::move(node));
        }
        else
            pending_.emplace(key, value);
        ++active_count_;
    }
    return sample;
}

void SkinCache::Commit() noexcept
{
    if (!preparing_) return;
    entries_.swap(pending_);
    RecyclePending();
    preparing_ = false;
}

void SkinCache::Abort() noexcept
{
    RecyclePending();
    preparing_ = false;
}

void SkinCache::RecyclePending() noexcept
{
    try
    {
        spare_nodes_.reserve(spare_nodes_.size() + pending_.size());
        while (!pending_.empty()) spare_nodes_.push_back(pending_.extract(pending_.begin()));
    }
    catch (...)
    {
        pending_.clear();
    }
}

void SkinCache::Clear() noexcept
{
    entries_.clear();
    Abort();
    active_count_ = 0;
}

} // namespace hs
