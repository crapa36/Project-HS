#include <hs/render_data/render_snapshot_storage.hpp>
#include <hs/render_data/material_schema.hpp>

#include <bit>
#include <array>
#include <string_view>
#include <type_traits>
#include <utility>

namespace hs
{

std::size_t RenderSceneInstanceKeyHash::operator()(
    RenderSceneInstanceKey key) const noexcept
{
    auto value = key.stable_id;
    value ^= static_cast<std::uint64_t>(key.fallback_ordinal) +
             0x9e3779b97f4a7c15ull + (value << 6u) + (value >> 2u);
    return static_cast<std::size_t>(value ^ (value >> 32u));
}

namespace
{
constexpr std::uint64_t kFnvOffset = 14695981039346656037ull;
constexpr std::uint64_t kFnvPrime = 1099511628211ull;

template <typename... Parts>
constexpr AssetId ProductAssetId(const Parts &...parts) noexcept
{
    auto hash = kFnvOffset;
    for (const std::string_view part : {std::string_view(parts)...})
        for (const auto character : part)
        {
            hash ^= static_cast<std::uint8_t>(character);
            hash *= kFnvPrime;
        }
    return {hash};
}

constexpr auto kArcherAsset = ProductAssetId("render/character/archer.rpkg");
constexpr auto kMonsterMeleeAsset = ProductAssetId("render/character/enemy_melee.rpkg");
constexpr auto kMonsterRangedAsset = ProductAssetId("render/character/enemy_ranged.rpkg");
constexpr auto kMonsterSuicideAsset = ProductAssetId("render/character/enemy_suicide.rpkg");
constexpr auto kBossFiveMinuteAsset = ProductAssetId("render/character/boss_5m.rpkg");
constexpr auto kBossTenMinuteAsset = ProductAssetId("render/character/boss_10m.rpkg");
constexpr auto kBossFinalAsset = ProductAssetId("render/character/boss_final.rpkg");
constexpr auto kEnemyProjectileAsset = ProductAssetId("render/character/enemy_gel_projectile.rpkg");
constexpr auto kEnvironmentGeometryAssets = [] {
    std::array<AssetId, render_data::kEnvironmentMaterialNames.size()> assets{};
    for (std::size_t ordinal = 0; ordinal < assets.size(); ++ordinal)
        assets[ordinal] = ProductAssetId("render/", render_data::kEnvironmentMaterialNames[ordinal], ".rpkg");
    return assets;
}();
// Terrain and the shared ground-detail material are flat products; the others own a directory.
constexpr auto kEnvironmentMaterialAssets = [] {
    std::array<AssetId, render_data::kAuthoredMaterialNames.size()> assets{};
    for (std::uint32_t ordinal = 0; ordinal < assets.size(); ++ordinal)
    {
        const auto name = render_data::kAuthoredMaterialNames[ordinal];
        assets[ordinal] = ordinal == render_data::kTerrainMaterialOrdinal ||
                ordinal == render_data::kGroundDetailMaterialOrdinal
            ? ProductAssetId("render/material/", name, ".rpkg")
            : ProductAssetId("render/material/", name, "/material.rpkg");
    }
    return assets;
}();

void HashByte(std::uint64_t &hash, std::uint8_t value) noexcept
{
    hash ^= value;
    hash *= kFnvPrime;
}

template <typename T>
void HashUnsigned(std::uint64_t &hash, T value) noexcept
{
    for (std::size_t byte = 0; byte < sizeof(T); ++byte)
        HashByte(hash, static_cast<std::uint8_t>(
                           (static_cast<std::make_unsigned_t<T>>(value) >> (byte * 8u)) & 0xffu));
}

void HashFloat(std::uint64_t &hash, float value) noexcept
{
    HashUnsigned(hash, std::bit_cast<std::uint32_t>(value));
}

AssetId PackagedRenderAsset(RenderMesh mesh, std::uint32_t variant) noexcept
{
    if (render_data::IsEnvironmentMesh(mesh))
        return kEnvironmentGeometryAssets[render_data::EnvironmentGeometryOrdinal(mesh, variant)];
    switch (mesh)
    {
    case RenderMesh::Archer:
        return kArcherAsset;
    case RenderMesh::MonsterMelee:
        return kMonsterMeleeAsset;
    case RenderMesh::MonsterRanged:
        return kMonsterRangedAsset;
    case RenderMesh::MonsterSuicide:
        return kMonsterSuicideAsset;
    case RenderMesh::BossFiveMinute:
        return kBossFiveMinuteAsset;
    case RenderMesh::BossTenMinute:
        return kBossTenMinuteAsset;
    case RenderMesh::BossFinal:
        return kBossFinalAsset;
    case RenderMesh::EnemyProjectile:
        return kEnemyProjectileAsset;
    default:
        return {};
    }
}
} // namespace

void PopulateRenderInstanceIdentity(RenderInstance &instance) noexcept
{
    if (instance.asset_id.value == 0)
        instance.asset_id = PackagedRenderAsset(instance.mesh, instance.environment_variant);
    // Geometry LOD products own vertices and fallback links; material identity
    // points at the shared canonical descriptor used by every LOD.
    if (instance.material_id.value == 0 && instance.asset_id.value != 0)
    {
        instance.material_id = render_data::IsEnvironmentMesh(instance.mesh)
            ? kEnvironmentMaterialAssets[render_data::EnvironmentGeometryMaterialOrdinal(
                  render_data::EnvironmentGeometryOrdinal(instance.mesh, instance.environment_variant))]
            : instance.asset_id;
    }
}

RenderInstance::Revisions DeriveRenderInstanceRevisions(
    const RenderInstance &instance) noexcept
{
    RenderInstance::Revisions revisions;
    revisions.pose = DeriveNamedAnimationPoseRevision(instance);
    revisions.transform = kFnvOffset;
    for (const auto value : {instance.position.x, instance.position.y, instance.position.z,
                             instance.yaw, instance.scale.x, instance.scale.y,
                             instance.scale.z, instance.surface_slope.x,
                             instance.surface_slope.y})
        HashFloat(revisions.transform, value);

    revisions.material = kFnvOffset;
    HashUnsigned(revisions.material, instance.material_id.value);
    HashUnsigned(revisions.material, instance.color_rgba);
    HashUnsigned(revisions.material, instance.status_visual_mask);

    revisions.content = kFnvOffset;
    HashUnsigned(revisions.content, instance.asset_id.value);
    HashUnsigned(revisions.content, static_cast<std::uint8_t>(instance.mesh));
    HashUnsigned(revisions.content, instance.environment_seed);
    HashUnsigned(revisions.content, instance.environment_variant);
    HashUnsigned(revisions.content, instance.vfx_owner_id);
    return revisions;
}

std::uint64_t DeriveAnimationPoseRevision(const AnimationPoseRef &pose) noexcept
{
    auto revision = kFnvOffset;
    HashUnsigned(revision, static_cast<std::uint8_t>(pose.clip));
    HashFloat(revision, pose.normalized_time);
    HashFloat(revision, pose.playback_rate);
    HashUnsigned(revision, static_cast<std::uint8_t>(pose.secondary_clip));
    HashFloat(revision, pose.secondary_normalized_time);
    HashFloat(revision, pose.secondary_playback_rate);
    HashFloat(revision, pose.secondary_weight);
    HashUnsigned(revision, static_cast<std::uint8_t>(pose.upper_body_clip));
    HashFloat(revision, pose.upper_body_normalized_time);
    HashFloat(revision, pose.upper_body_playback_rate);
    HashFloat(revision, pose.upper_body_weight);
    return revision;
}

std::uint64_t DeriveNamedAnimationPoseRevision(const RenderInstance &instance) noexcept
{
    if (instance.animation_clip_id.value == 0) return 0;
    auto revision = kFnvOffset;
    HashUnsigned(revision, instance.animation_clip_id.value);
    HashUnsigned(revision, std::bit_cast<std::uint64_t>(instance.animation_time_seconds));
    HashFloat(revision, instance.animation_playback_rate);
    return revision;
}

void PopulateRenderInstanceRevisions(RenderInstance &instance) noexcept
{
    PopulateRenderInstanceIdentity(instance);
    if (instance.animation_clip_id.value == 0 && instance.revisions.transform != 0 &&
        instance.revisions.material != 0 && instance.revisions.content != 0)
        return;
    const auto derived = DeriveRenderInstanceRevisions(instance);
    if (instance.animation_clip_id.value != 0) instance.revisions.pose = derived.pose;
    if (instance.revisions.transform == 0) instance.revisions.transform = derived.transform;
    if (instance.revisions.material == 0) instance.revisions.material = derived.material;
    if (instance.revisions.content == 0) instance.revisions.content = derived.content;
}

RenderSnapshotStorage::RenderSnapshotStorage(std::size_t instance_capacity,
                                             std::size_t pose_capacity,
                                             std::size_t light_capacity,
                                             std::size_t ui_capacity)
{
    instances_.reserve(instance_capacity);
    poses_.reserve(pose_capacity);
    lights_.reserve(light_capacity);
    ui_.reserve(ui_capacity);
    persistent_vfx_.reserve(instance_capacity);
}

RenderSnapshotStorage &RenderSnapshotStorage::operator=(const RenderSnapshotStorage &other)
{
    if (this == &other) return *this;

    retained_dynamic_identity_valid_ = false;
    header = other.header;
    camera = other.camera;
    instances_ = other.instances_;
    poses_ = other.poses_;
    captured_instances_ = other.captured_instances_;
    lights_ = other.lights_;
    ui_ = other.ui_;
    persistent_vfx_ = other.persistent_vfx_;
    ripples_ = other.ripples_;
    static_scene_ = other.static_scene_;
    retained_session_id_ = other.retained_session_id_;
    retained_dynamic_pair_revision_ = other.retained_dynamic_pair_revision_;
    retained_tick_ = other.retained_tick_;
    retained_dynamic_identity_valid_ = other.retained_dynamic_identity_valid_;
    return *this;
}

RenderSnapshotStorage::RenderSnapshotStorage(RenderSnapshotStorage &&other) noexcept
    : header(other.header), camera(other.camera), instances_(std::move(other.instances_)),
      poses_(std::move(other.poses_)), captured_instances_(std::move(other.captured_instances_)),
      lights_(std::move(other.lights_)), ui_(std::move(other.ui_)),
      persistent_vfx_(std::move(other.persistent_vfx_)),
      ripples_(std::move(other.ripples_)), static_scene_(std::move(other.static_scene_)),
      retained_dynamic_identity_valid_(std::exchange(other.retained_dynamic_identity_valid_, false)),
      retained_session_id_(other.retained_session_id_),
      retained_dynamic_pair_revision_(other.retained_dynamic_pair_revision_),
      retained_tick_(other.retained_tick_)
{
}

RenderSnapshotStorage &RenderSnapshotStorage::operator=(RenderSnapshotStorage &&other) noexcept
{
    if (this == &other)
    {
        retained_dynamic_identity_valid_ = false;
        return *this;
    }

    header = other.header;
    camera = other.camera;
    instances_ = std::move(other.instances_);
    poses_ = std::move(other.poses_);
    captured_instances_ = std::move(other.captured_instances_);
    lights_ = std::move(other.lights_);
    ui_ = std::move(other.ui_);
    persistent_vfx_ = std::move(other.persistent_vfx_);
    ripples_ = std::move(other.ripples_);
    static_scene_ = std::move(other.static_scene_);
    retained_dynamic_identity_valid_ = std::exchange(other.retained_dynamic_identity_valid_, false);
    retained_session_id_ = other.retained_session_id_;
    retained_dynamic_pair_revision_ = other.retained_dynamic_pair_revision_;
    retained_tick_ = other.retained_tick_;
    return *this;
}

void RenderSnapshotStorage::Clear() noexcept
{
    retained_dynamic_identity_valid_ = false;
    instances_.clear();
    poses_.clear();
    captured_instances_.clear();
    lights_.clear();
    ui_.clear();
    persistent_vfx_.clear();
    ripples_.clear();
    static_scene_.reset();
}

void RenderSnapshotStorage::CopyDynamicFrom(const RenderSnapshot &sample)
{
    retained_dynamic_identity_valid_ = false;
    header = sample.header;
    camera = sample.camera;
    instances_.assign(sample.instances.begin(), sample.instances.end());
    poses_.assign(sample.poses.begin(), sample.poses.end());
    captured_instances_.assign(sample.captured_instances.begin(), sample.captured_instances.end());
    lights_.assign(sample.lights.begin(), sample.lights.end());
    persistent_vfx_.assign(sample.persistent_vfx.begin(), sample.persistent_vfx.end());
    ripples_.assign(sample.ripples.begin(), sample.ripples.end());
    static_scene_ = sample.static_scene;
    ui_.clear();
}

bool RenderSnapshotStorage::CopyRetainedDynamicFrom(const RenderSnapshot &sample)
{
    header = sample.header;
    camera = sample.camera;
    static_scene_ = sample.static_scene;
    ui_.clear();

    const bool identified = sample.header.session_id != 0 &&
        sample.header.dynamic_pair_revision != 0;
    if (identified && retained_dynamic_identity_valid_ &&
        retained_session_id_ == sample.header.session_id &&
        retained_tick_ == sample.header.tick &&
        retained_dynamic_pair_revision_ == sample.header.dynamic_pair_revision)
        return false;

    retained_dynamic_identity_valid_ = false;
    instances_.assign(sample.instances.begin(), sample.instances.end());
    poses_.assign(sample.poses.begin(), sample.poses.end());
    captured_instances_.assign(sample.captured_instances.begin(), sample.captured_instances.end());
    lights_.assign(sample.lights.begin(), sample.lights.end());
    persistent_vfx_.assign(sample.persistent_vfx.begin(), sample.persistent_vfx.end());
    ripples_.assign(sample.ripples.begin(), sample.ripples.end());
    if (identified)
    {
        retained_session_id_ = sample.header.session_id;
        retained_tick_ = sample.header.tick;
        retained_dynamic_pair_revision_ = sample.header.dynamic_pair_revision;
        retained_dynamic_identity_valid_ = true;
    }
    return true;
}

void RenderSnapshotStorage::AddInstance(const RenderInstance &instance)
{
    retained_dynamic_identity_valid_ = false;
    instances_.push_back(instance);
}

void RenderSnapshotStorage::AddPose(const AnimationPoseRef &pose)
{
    retained_dynamic_identity_valid_ = false;
    poses_.push_back(pose);
}

void RenderSnapshotStorage::AddCapturedInstance(const CapturedRenderInstance &capture)
{
    retained_dynamic_identity_valid_ = false;
    captured_instances_.push_back(capture);
}

void RenderSnapshotStorage::AddLight(const LightView &light)
{
    retained_dynamic_identity_valid_ = false;
    lights_.push_back(light);
}

void RenderSnapshotStorage::AddUi(const UiModel &ui)
{
    ui_.push_back(ui);
}

void RenderSnapshotStorage::AddPersistentVfx(const PersistentVfxVisual &visual)
{
    retained_dynamic_identity_valid_ = false;
    persistent_vfx_.push_back(visual);
}

void RenderSnapshotStorage::SetRipples(std::span<const WaterRipple> ripples)
{
    retained_dynamic_identity_valid_ = false;
    ripples_.assign(ripples.begin(), ripples.end());
}

std::vector<UiModel> RenderSnapshotStorage::TakeUiModels()
{
    auto models = std::move(ui_);
    ui_.reserve(models.capacity());
    return models;
}

std::size_t RenderSnapshotStorage::InstanceCount() const noexcept
{
    return instances_.size();
}

RenderSnapshot RenderSnapshotStorage::View() const noexcept
{
    return {header, instances_, poses_, lights_, ui_, persistent_vfx_, camera,
            static_scene_, captured_instances_, ripples_};
}

void RenderSnapshotStorage::SetStaticScene(
    std::shared_ptr<const StaticRenderScene> scene) noexcept
{
    static_scene_ = std::move(scene);
}

} // namespace hs
