#include "character_products.hpp"
#include <nlohmann/json.hpp>
#include "geometry_cooker.hpp"
#include <hs/render_data/material_ir.hpp>
#include <hs/render_data/texture_package.hpp>
#include <hs/core/sha256.hpp>
#ifdef _WIN32
#include <DirectXMath.h>
#endif

#include <algorithm>
#include <cmath>
#include <bit>
#include <cstring>
#include <iterator>
#include <limits>
#include <span>
#include <stdexcept>
#include <utility>
#include <map>
#include <tuple>

namespace hs::content
{
namespace
{
namespace rd = render_data;
void Require(bool value, const std::string &message)
{
    if (!value) throw std::runtime_error("Character products: " + message);
}

std::uint32_t HeroOrdinal(const std::string &name)
{
    const auto found = std::ranges::find(rd::kCharacterMaterialNames, name);
    Require(found != rd::kCharacterMaterialNames.end(), "unknown authored hero material: " + name);
    return static_cast<std::uint32_t>(found - rd::kCharacterMaterialNames.begin());
}

void AppendMonsterIntervalBounds(rd::MonsterCharacterData &data,
    std::span<const std::array<float,16>> final_matrices,const CharacterIR &character,
    const rd::GeometryData &geometry,std::uint16_t lod)
{
    constexpr double u=0x1p-24;
    constexpr double gamma=(64*u)/(1-64*u);
    double position_l1{};
    for(const auto &vertex:geometry.vertices)
        position_l1=std::max(position_l1,std::abs(double(vertex.position[0]))+
            std::abs(double(vertex.position[1]))+std::abs(double(vertex.position[2])));
    struct FrameBounds {
        std::array<double,3> low{INFINITY,INFINITY,INFINITY},high{-INFINITY,-INFINITY,-INFINITY},magnitude{};
    };
    for(const auto &clip:character.clips)
    {
        if(!clip.frame_count) continue;
        const auto evaluate=[&](std::uint32_t frame) {
            FrameBounds result;
            for(const auto &vertex:geometry.vertices)
                for(std::size_t row=0;row<3;++row)
                {
                    double position{},absolute{};
                    for(std::size_t column=0;column<4;++column)
                    {
                        double matrix{},matrix_absolute{};
                        for(std::size_t lane=0;lane<4;++lane)
                        {
                            const auto &m=final_matrices[clip.first_transform+frame*character.bone_count+vertex.bone_indices[lane]];
                            const double term=double(m[row*4+column])*vertex.bone_weights[lane];
                            matrix+=term; matrix_absolute+=std::abs(term);
                        }
                        const double p=column==3?1.0:double(vertex.position[column]);
                        position+=matrix*p;absolute+=matrix_absolute*std::abs(p);
                    }
                    result.low[row]=std::min(result.low[row],position);result.high[row]=std::max(result.high[row],position);
                    result.magnitude[row]=std::max(result.magnitude[row],absolute);
                }
            return result;
        };
        auto current=evaluate(0);
        for(std::uint32_t frame=0;frame<clip.frame_count;++frame)
        {
            const auto next=frame+1<clip.frame_count?evaluate(frame+1):current;
            rd::CharacterIntervalBound bound; bound.lod=lod;bound.clip=clip.clip;bound.frame=frame;
            for(std::size_t row=0;row<3;++row)
            {
                const double low=std::min(current.low[row],next.low[row]);
                const double high=std::max(current.high[row],next.high[row]);
                const double magnitude=std::max(current.magnitude[row],next.magnitude[row]);
                const double margin=gamma*magnitude+64*double(std::numeric_limits<float>::min())*(1+position_l1);
                const double pad=margin+data.bubble_amplitude;
                if(!std::isfinite(low) || !std::isfinite(high) ||
                    magnitude>=std::numeric_limits<float>::max()/128 ||
                    std::max(std::abs(low-pad),std::abs(high+pad))>=std::numeric_limits<float>::max()/4)
                {
                    data.flags&=~rd::kMonsterBoundsPositionEnclosure;
                    bound.minimum[row]=-std::numeric_limits<float>::max();
                    bound.maximum[row]=std::numeric_limits<float>::max();
                    continue;
                }
                data.numerical_margin=std::max(data.numerical_margin,
                    std::nextafter(static_cast<float>(margin),std::numeric_limits<float>::infinity()));
                bound.minimum[row]=std::nextafter(static_cast<float>(low-pad),-std::numeric_limits<float>::infinity());
                bound.maximum[row]=std::nextafter(static_cast<float>(high+pad),std::numeric_limits<float>::infinity());
            }
            data.interval_bounds.push_back(bound);
            current=next;
        }
    }
}
std::vector<rd::ExpandedVertex> ExpandGeometry(const rd::GeometryData &geometry)
{
    std::vector<rd::ExpandedVertex> expanded;expanded.reserve(geometry.indices.size());
    for(const auto index:geometry.indices) expanded.push_back(geometry.vertices[index]);
    return expanded;
}

rd::GeometryMetadata DescribeGeometry(const rd::GeometryData &geometry,
    std::uint16_t lod,std::uint16_t page_dependency,float error)
{
    rd::GeometryMetadata metadata;
    metadata.flags=geometry.flags;
    metadata.vertex_count=static_cast<std::uint32_t>(geometry.vertices.size());
    metadata.index_count=static_cast<std::uint32_t>(geometry.indices.size());
    metadata.submesh_count=static_cast<std::uint32_t>(geometry.submeshes.size());
    metadata.meshlet_count=static_cast<std::uint32_t>(geometry.meshlets.size());
    metadata.vertex_ref_count=static_cast<std::uint32_t>(geometry.meshlet_vertex_refs.size());
    metadata.bounds=geometry.bounds;metadata.lod=lod;
    metadata.page_dependency_index=page_dependency;metadata.geometric_error=error;
    metadata.error_method_abi=lod?rd::kSkinnedPoseErrorMethodAbi:rd::kGeometryErrorMethodAbi;
    for(const auto &vertex:geometry.vertices)
        metadata.max_material_index=std::max(metadata.max_material_index,std::uint32_t(vertex.material_index));
    return metadata;
}

constexpr std::array<double,2> kMonsterLodTriangleRatios{0.25,0.08};
constexpr std::size_t kReducibleMonsterTriangles=4000;

std::array<double,3> SkinPosition(const rd::ExpandedVertex &vertex,
    std::span<const std::array<float,16>> palette)
{
    std::array<double,3> result{};
    for(std::size_t row=0;row<3;++row)
        for(std::size_t column=0;column<4;++column)
        {
            double matrix{};
            for(std::size_t lane=0;lane<4;++lane)
                matrix+=double(palette[vertex.bone_indices[lane]][row*4+column])*vertex.bone_weights[lane];
            result[row]+=matrix*(column==3?1.0:double(vertex.position[column]));
        }
    return result;
}

// How far the full mesh leaves the reduced surface over all animation frames, ignoring the worst tenth of
// its vertices: folds such as the mouth rim deviate far more than the outline a viewer follows.
double MonsterLodPoseError(const CharacterIR &character, const rd::MonsterCharacterData &monster,
    std::span<const rd::ExpandedVertex> fine, std::span<const rd::ExpandedVertex> coarse)
{
    const auto witnesses=geometry_content::BuildSurfaceWitnesses(fine,coarse);
    std::vector<double> errors(fine.size());
    std::vector<std::array<double,3>> posed(coarse.size());
    for(const auto &clip:character.clips)
        for(std::uint32_t frame=0;frame<clip.frame_count;++frame)
        {
            const auto palette=std::span(monster.final_matrices).subspan(
                clip.first_transform+std::size_t(frame)*character.bone_count,character.bone_count);
            for(std::size_t i=0;i<coarse.size();++i) posed[i]=SkinPosition(coarse[i],palette);
            for(std::size_t i=0;i<fine.size();++i)
            {
                const auto source=SkinPosition(fine[i],palette);
                const auto &weights=witnesses[i].target_barycentric;
                const auto *target=posed.data()+witnesses[i].target_triangle*3;
                double squared{};
                for(std::size_t axis=0;axis<3;++axis)
                {
                    double delta=source[axis];
                    for(std::size_t k=0;k<3;++k) delta-=weights[k]*target[k][axis];
                    squared+=delta*delta;
                }
                errors[i]=std::max(errors[i],squared);
            }
        }
    const auto accepted=errors.begin()+static_cast<std::ptrdiff_t>(errors.size()*9/10);
    std::ranges::nth_element(errors,accepted);
    return std::sqrt(*accepted);
}
}

render_data::MonsterCharacterData CookMonsterCharacterData(const CharacterIR &character,
    const render_data::GeometryData &geometry, const render_data::GeometryMetadata &metadata,
    bool suicide_bubble)
{
#ifndef _WIN32
    (void)character; (void)geometry; (void)metadata; (void)suicide_bubble;
    throw std::runtime_error("Monster palette cooking requires the native DirectXMath float contract");
#else
    rd::ValidateCharacterSource(character,false);
    rd::ValidateGeometryPage(metadata,geometry);
    Require(character.bone_names.size()==character.bone_count,"monster skeleton name count mismatch");
    for (const auto &vertex : geometry.vertices)
    {
        float sum{};
        for (std::size_t lane=0;lane<4;++lane)
        {
            Require(vertex.bone_indices[lane]<character.bone_count &&
                std::isfinite(vertex.bone_weights[lane]) && vertex.bone_weights[lane]>=0 && vertex.bone_weights[lane]<=1,
                "invalid final geometry skin influence");
            sum+=vertex.bone_weights[lane];
        }
        Require(std::abs(sum-1.0f)<=0.001f,"final geometry skin weights are not normalized");
    }
    rd::MonsterCharacterData data; data.bone_count=character.bone_count; data.lods.push_back(metadata);
    data.flags=suicide_bubble?rd::kMonsterDeformationSuicideBubble:rd::kMonsterBoundsPositionEnclosure;
    data.bubble_amplitude=suicide_bubble?0.006f:0.0f;
    hs::Sha256Stream identity;
    const auto integer=[&](std::uint64_t value,std::size_t width) {
        std::array<std::byte,8> bytes{};
        for(std::size_t i=0;i<width;++i) bytes[i]=std::byte((value>>(i*8))&255);
        identity.Add(std::span(bytes).first(width));
    };
    integer(rd::kMonsterDeformationAbi,4); integer(character.bone_count,4);
    for(std::size_t bone=0;bone<character.bone_count;++bone)
    {
        const auto &name=character.bone_names[bone]; integer(name.size(),4);
        identity.Add(std::as_bytes(std::span(name.data(),name.size())));
        integer(character.parents[bone],2);
        for(float value:character.inverse_bind_matrices[bone]) integer(std::bit_cast<std::uint32_t>(value),4);
    }
    data.skeleton_binding=identity.Finish();
    data.final_matrices.reserve(character.transforms.size());
    for(const auto &clip:character.clips)
    {
        Require(clip.first_transform==data.final_matrices.size(),"monster source clip ranges are not contiguous");
        for(std::uint32_t frame=0;frame<clip.frame_count;++frame)
        {
            std::array<DirectX::XMFLOAT4X4,kMaxCharacterBones> globals{};
            for(std::uint32_t bone=0;bone<character.bone_count;++bone)
            {
                const auto &local=character.transforms[clip.first_transform+frame*character.bone_count+bone];
                const auto local_matrix=DirectX::XMMatrixScaling(local.scale[0],local.scale[1],local.scale[2]) *
                    DirectX::XMMatrixRotationQuaternion(DirectX::XMVectorSet(local.rotation[0],local.rotation[1],local.rotation[2],local.rotation[3])) *
                    DirectX::XMMatrixTranslation(local.translation[0],local.translation[1],local.translation[2]);
                const auto parent=character.parents[bone];
                const auto global=parent==std::numeric_limits<std::uint16_t>::max()?local_matrix:
                    local_matrix*DirectX::XMLoadFloat4x4(&globals[parent]);
                DirectX::XMStoreFloat4x4(&globals[bone],global);
                DirectX::XMFLOAT4X4 inverse_bind{};
                std::memcpy(&inverse_bind,character.inverse_bind_matrices[bone].data(),sizeof(inverse_bind));
                const auto skin=DirectX::XMMatrixTranspose(DirectX::XMLoadFloat4x4(&inverse_bind))*global;
                const auto determinant=DirectX::XMVectorGetX(DirectX::XMMatrixDeterminant(skin));
                Require(std::isfinite(determinant) && determinant>0.0001f &&
                    !DirectX::XMMatrixIsNaN(skin) && !DirectX::XMMatrixIsInfinite(skin),"Monster animation produced an invalid skin pose.");
                DirectX::XMFLOAT4X4 stored{};
                DirectX::XMStoreFloat4x4(&stored,DirectX::XMMatrixTranspose(skin));
                auto &matrix=data.final_matrices.emplace_back(); std::memcpy(matrix.data(),&stored,sizeof(stored));
            }
        }
    }
    AppendMonsterIntervalBounds(data,data.final_matrices,character,geometry,0);
    return data;
#endif
}

std::vector<CharacterMaterialSelection> PrepareCharacterMaterialSelections(
    const CharacterIR &character, std::string_view stem, const nlohmann::json &authoring)
{
    Require(authoring.is_object() && authoring.size() == 2 && authoring.at("version") == 1 &&
        authoring.at("characters").is_object() && authoring.at("characters").contains(stem),
        "missing authored character material table for " + std::string(stem));
    const auto &rules = authoring.at("characters").at(stem);
    Require(rules.is_array() && !rules.empty(), "expected material identity rules");
    Require(character.materials.size() == character.material_count, "imported material slot count mismatch");
    std::vector<CharacterMaterialSelection> result;
    for (std::size_t slot = 0; slot < character.materials.size(); ++slot)
    {
        const auto &material = character.materials[slot];
        const nlohmann::json *selected{};
        for (const auto &rule : rules)
        {
            Require(rule.is_object() && (rule.contains("name") != rule.contains("diffuse")) &&
                (rule.contains("material") != rule.contains("materials")) && rule.size() == 2,
                "invalid material identity rule");
            const auto key = rule.contains("name") ? "name" : "diffuse";
            Require(rule.at(key).is_string(), "material identity key must be a string");
            const auto matches = rule.at(key) == (rule.contains("name") ? material.name : material.diffuse.filename().string());
            if (!matches) continue;
            Require(selected == nullptr, "ambiguous material identity for slot " + std::to_string(slot));
            selected = &rule;
        }
        Require(selected != nullptr, "unknown FBX material slot " + std::to_string(slot) +
            " name=" + material.name + " diffuse=" + material.diffuse.filename().string());
        const auto append_material = [&](const std::string &material_name) {
            const auto ordinal = HeroOrdinal(material_name);
            const auto existing = std::ranges::find_if(result, [&](const auto &binding) {
                return binding.slot == slot && binding.hero_ordinal == ordinal;
            });
            Require(existing == std::ranges::end(result), "duplicate material identity for FBX slot " + std::to_string(slot));
            result.push_back({static_cast<std::uint16_t>(slot), ordinal});
        };
        if (selected->contains("material"))
        {
            Require(selected->at("material").is_string(), "material identity must be a string");
            append_material(selected->at("material").get<std::string>());
        }
        else
        {
            const auto &materials = selected->at("materials");
            Require(materials.is_array() && !materials.empty() && materials.size() <= 2,
                "materials identity list must contain one or two materials");
            for (const auto &material_name : materials)
            {
                Require(material_name.is_string(), "material identity must be a string");
                append_material(material_name.get<std::string>());
            }
        }
    }
    return result;
}

std::vector<CharacterProduct> BuildCharacterProducts(
    const CharacterIR &character, std::string_view stem_view,
    std::span<const CharacterMaterialSelection> materials,
    std::span<const CharacterMaterialDomainSelection> material_domains)
{
    const std::string stem(stem_view);
    Require(!stem.empty() && std::ranges::all_of(stem, [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    }), "invalid character product stem");
    rd::ValidateCharacterSource(character, stem == "archer");
    const auto metadata_id = "render/character/" + stem + ".rpkg";
    const auto page_id = "render/geometry/character/" + stem + ".rpage";
    const auto animation_id = "render/animation/" + stem + ".rpkg";
    std::vector<rd::ExpandedVertex> expanded;
    expanded.reserve(character.vertices.size());
    for (const auto &v : character.vertices)
        expanded.push_back({v.position, v.normal, v.bone_indices, v.bone_weights,
            v.uv, v.tangent, v.material_index, v.reserved});
    using CompatibleProfile = std::tuple<std::uint8_t, std::uint32_t, std::array<std::uint32_t, 4>>;
    std::map<CompatibleProfile, std::uint32_t> profile_groups;
    std::vector<geometry_content::OpticalMaterialProfile> optical_profiles(character.material_count);
    for (std::uint32_t slot = 0; slot < character.material_count; ++slot)
    {
        std::vector<std::uint32_t> ordinals;
        for (const auto &binding : materials) if (binding.slot == slot) ordinals.push_back(binding.hero_ordinal);
        std::ranges::sort(ordinals);
        ordinals.erase(std::unique(ordinals.begin(), ordinals.end()), ordinals.end());
        if (ordinals.empty()) continue;
        std::optional<CompatibleProfile> compatible;
        bool valid = true;
        for (const auto ordinal : ordinals)
        {
            const auto domain = std::ranges::find(material_domains, ordinal,
                &CharacterMaterialDomainSelection::hero_ordinal);
            if (domain == material_domains.end())
            { valid = false; break; }
            if (domain->domain != rd::CharacterMaterialDomain::Translucent) continue;
            if ((domain->surface.capability_mask & static_cast<std::uint32_t>(
                    rd::MaterialClosureCapability::SolidTransmission)) == 0)
            { valid = false; break; }
            const CompatibleProfile current = domain->surface.has_static_solid_transmission_profile
                ? CompatibleProfile{1, 0, domain->surface.solid_transmission_profile}
                : CompatibleProfile{2, ordinal, {}};
            if (compatible && *compatible != current) { valid = false; break; }
            compatible = current;
        }
        if (!valid || !compatible) continue;
        auto [group, inserted] = profile_groups.try_emplace(*compatible,
            static_cast<std::uint32_t>(profile_groups.size()) + 1u);
        (void)inserted;
        optical_profiles[slot] = {group->second, true};
    }
    const auto geometry = geometry_content::CookGeometry(expanded, rd::kGeometryFlagSkinned,
        optical_profiles);
    std::vector<rd::GeometryData> lod_geometries;
    std::vector<double> lod_errors;
    std::optional<rd::MonsterCharacterData> monster;
    if(stem!="archer")
    {
        monster=CookMonsterCharacterData(character,geometry,DescribeGeometry(geometry,0,0,0),stem=="enemy_suicide");
        const auto fine=ExpandGeometry(geometry);
        for(const double triangle_ratio:kMonsterLodTriangleRatios)
        {
            if(geometry.indices.size()/3<kReducibleMonsterTriangles) break;
            const auto lod=static_cast<std::uint16_t>(lod_geometries.size()+1);
            const auto &previous=lod_geometries.empty()?geometry:lod_geometries.back();
            auto reduced=geometry_content::CookGeometry(
                geometry_content::SimplifySkinnedGeometry(geometry,triangle_ratio),rd::kGeometryFlagSkinned,optical_profiles);
            if(reduced.indices.size()>=previous.indices.size() || reduced.vertices.size()>=previous.vertices.size()) break;
            AppendMonsterIntervalBounds(*monster,monster->final_matrices,character,reduced,lod);
            lod_errors.push_back(MonsterLodPoseError(character,*monster,fine,ExpandGeometry(reduced)));
            lod_geometries.push_back(std::move(reduced));
        }
    }
    std::vector<std::string> dependencies{page_id};
    for(std::size_t lod=0;lod<lod_geometries.size();++lod)
        dependencies.push_back("render/geometry/character/"+stem+"_lod"+std::to_string(lod+1)+".rpage");
    for (std::uint32_t slot = 0; slot < character.material_count; ++slot)
        for (const auto *semantic : {"diffuse", "normal"})
        {
            const auto name = stem + "_" + semantic + "_" + std::to_string(slot);
            dependencies.push_back("character/" + name + ".dds");
            dependencies.push_back("render/texture/" + name + ".rpkg");
        }
    bool monster_pbr{};
    for (const auto &binding : materials)
    {
        Require(binding.hero_ordinal < rd::kCharacterMaterialNames.size(), "invalid hero material ordinal");
        const auto name = rd::kCharacterMaterialNames[binding.hero_ordinal];
        dependencies.push_back("render/material/" + std::string(name) + "/material.rpkg");
        monster_pbr |= name == "monster_pbr";
    }
    if (monster_pbr)
        for (const auto *name : {"monster_basecolor", "monster_emissive", "monster_ram"})
            dependencies.push_back("render/texture/" + std::string(name) + ".rpkg");
    const auto &named = character.animation_extension;
    if (!named.clips.empty())
    {
        rd::ValidateCharacterAnimationBinding(named, character, MakeAssetId(metadata_id));
        dependencies.push_back(animation_id);
    }
    std::ranges::sort(dependencies);
    dependencies.erase(std::unique(dependencies.begin(), dependencies.end()), dependencies.end());
    Require(dependencies.size() < 65536u, "too many character dependencies");
    std::vector<rd::CharacterMaterialBinding> bindings;
    for (const auto &binding : materials)
    {
        const auto id = "render/material/" + std::string(rd::kCharacterMaterialNames[binding.hero_ordinal]) + "/material.rpkg";
        const auto domain = std::ranges::find(material_domains, binding.hero_ordinal,
            &CharacterMaterialDomainSelection::hero_ordinal);
        Require(domain != material_domains.end(), "character material domain was not derived from its upstream package");
        bindings.push_back({binding.slot,
            static_cast<std::uint16_t>(std::ranges::find(dependencies, id) - dependencies.begin()),
            binding.hero_ordinal, domain->domain});
    }
    (void)rd::EncodeCharacterMaterialBindings(bindings, dependencies, character.material_count);

    const auto page_dependency=static_cast<std::uint16_t>(
        std::ranges::find(dependencies,page_id)-dependencies.begin());
    const auto metadata=DescribeGeometry(geometry,0,page_dependency,0);
    std::vector<CharacterProduct> products;
    if(monster)
    {
        monster->lods.front()=metadata;
        for(std::size_t index=0;index<lod_geometries.size();++index)
        {
            const auto lod=static_cast<std::uint16_t>(index+1);
            const auto id="render/geometry/character/"+stem+"_lod"+std::to_string(lod)+".rpage";
            const auto dep=static_cast<std::uint16_t>(std::ranges::find(dependencies,id)-dependencies.begin());
            const auto rounded=std::nextafter(static_cast<float>(lod_errors[index]),std::numeric_limits<float>::infinity());
            monster->lods.push_back(DescribeGeometry(lod_geometries[index],lod,dep,
                std::max(rounded,monster->lods.back().geometric_error)));
        }
    }
    products.push_back({metadata_id, stem + ".rpkg", dependencies,
        rd::BuildCharacterMetadataPackage(MakeAssetId(metadata_id), dependencies, character, metadata, bindings,
            monster?&*monster:nullptr)});
    products.push_back({page_id, stem + ".rpage", {},
        rd::BuildGeometryPage(MakeAssetId(page_id), {}, geometry)});
    for(std::size_t index=0;index<lod_geometries.size();++index)
    {
        const auto lod=index+1;
        const auto id="render/geometry/character/"+stem+"_lod"+std::to_string(lod)+".rpage";
        products.push_back({id,stem+"_lod"+std::to_string(lod)+".rpage",{},
            rd::BuildGeometryPage(MakeAssetId(id),{},lod_geometries[index])});
    }
    if (!named.clips.empty())
        products.push_back({animation_id, stem + "_animation.rpkg", {},
            rd::BuildCharacterAnimationExtension(MakeAssetId(animation_id), {}, named)});
    return products;
}

PreparedCharacterBinding PrepareCharacterBinding(
    std::string_view logical_id, std::span<const std::byte> metadata_bytes)
{
    const auto prefix = std::string_view("render/character/");
    Require(logical_id.starts_with(prefix) && logical_id.ends_with(".rpkg"), "invalid character identity");
    auto package = rd::ReadPackage(metadata_bytes, MakeAssetId(logical_id));
    auto character = rd::DecodeCharacterMetadataPackage(package, logical_id == "render/character/archer.rpkg");
    Require((logical_id == "render/character/archer.rpkg") == !character.monster,
        "character product has the wrong deformation representation; recook the character product");
    Require(std::ranges::none_of(package.dependencies, [](const std::string &id) {
        return id.ends_with(".meshbin") || id.ends_with("_materials.json");
    }), "legacy character exchange dependency");
    return {std::string(logical_id), std::move(package), std::move(character)};
}

}
