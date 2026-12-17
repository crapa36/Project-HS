#include "environment_texture_cooker.hpp"
#include "../AssetPipeline/action.hpp"
#include <hs/render_data/environment_textures.hpp>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <DirectXTex.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <list>
#include <map>
#include <set>
#include <queue>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace hs::content
{
namespace
{
namespace rd = hs::render_data;
using Json = nlohmann::json;
struct Pixel { float r{}, g{}, b{}, a{}; };
struct Rect { int page{}, x{}, y{}, w{}, h{}; };
struct Group { std::string name; std::vector<Json> pages; std::vector<Rect> rects; bool foliage{}; int edge{}; };
struct RoleGroup { Group group; const rd::EnvironmentTexture* texture{}; };
void Check(HRESULT hr, const std::string& action) { if (FAILED(hr)) throw std::runtime_error(action + " (HRESULT " + std::to_string(hr) + ")"); }
const rd::TextureDescription& GroupShape(std::string_view group)
{
    for (const auto& texture : rd::kEnvironmentTextures)
        if (texture.group == group) return texture.description;
    throw std::runtime_error("Unknown environment texture group " + std::string(group));
}
Group MakeGroup(std::string name, bool foliage = false)
{
    Group group{std::move(name)};
    group.foliage = foliage;
    group.edge = static_cast<int>(GroupShape(group.name).width);
    return group;
}
Json Read(const std::filesystem::path& root)
{
    std::ifstream input(asset_pipeline::NativeFilePath(root / "project_hs_environment_materials_v9_LEAN.json"));
    if (!input) throw std::runtime_error("Missing environment material manifest");
    Json j; input >> j;
    if (j.at("schema_version") != 9 || j.at("target").at("texture_size_px") != GroupShape("bark").width ||
        j.at("terrain").at("texture_size_px") != GroupShape("terrain").width ||
        j.at("texture_cook").at("mip_levels").at("opaque") != GroupShape("bark").mip_count ||
        j.at("texture_cook").at("mip_levels").at("foliage") != GroupShape("grass").mip_count)
        throw std::runtime_error("Unsupported environment texture contract");
    std::ifstream baked_input(asset_pipeline::NativeFilePath(root / "baked_materials.json"));
    if (!baked_input) throw std::runtime_error("Missing Blender baked material manifest");
    Json baked; baked_input >> baked;
    if (baked.at("version") != 1)
        throw std::runtime_error("Invalid Blender baked material arrays");
    j["baked_materials"] = std::move(baked);
    return j;
}
std::vector<Group> Groups(const Json& j)
{
    std::vector<Group> groups;
    auto terrain = MakeGroup("terrain");
    for (const auto& layer : j.at("terrain").at("layers")) {
        if (layer.at("slice").get<size_t>() != terrain.pages.size()) throw std::runtime_error("Environment terrain slices must be ordered");
        terrain.pages.push_back(layer.at("textures"));
    }
    groups.push_back(std::move(terrain));
    auto water = MakeGroup("water");
    water.pages.push_back(Json{{"normal", "textures/meadow_water_normal.png"}});
    groups.push_back(std::move(water));
    for (const auto& material : j.at("opaque_mesh").at("materials")) {
        const auto id = material.at("id").get<std::string>();
        if (id != "mesh_rock" && id != "mesh_bark" && id != "mesh_ground_detail") throw std::runtime_error("Unknown environment material " + id);
        auto group = MakeGroup(id.substr(5));
        for (const auto &page : j.at("baked_materials").at(group.name)) group.pages.push_back(page);
        groups.push_back(std::move(group));
    }
    for (const auto* name : {"grass", "leaf"}) {
        const auto& f = j.at("foliage").at(name);
        auto g = MakeGroup(name, true);
        for (const auto& page : f.at("pages")) {
            auto baked_page = page;
            baked_page["normal"] = j.at("baked_materials").at("foliage_normals").at(name).at(g.pages.size());
            g.pages.push_back(std::move(baked_page));
        }
        for (const auto& e : f.at("entries")) {
            if (e.size() != 6 || !e[5].is_string()) throw std::runtime_error("Invalid foliage entry");
            Rect r{e[0].get<int>(), e[1].get<int>(), e[2].get<int>(), e[3].get<int>(), e[4].get<int>()};
            if (r.page < 0 || r.page >= static_cast<int>(g.pages.size()) || r.x < 48 || r.y < 48 || r.w <= 0 || r.h <= 0 || r.x+r.w+48 > g.edge || r.y+r.h+48 > g.edge)
                throw std::runtime_error("Invalid foliage rectangle/gutter");
            for (const auto& old : g.rects)
                if (old.page == r.page && old.x-48 < r.x+r.w+48 && r.x-48 < old.x+old.w+48 && old.y-48 < r.y+r.h+48 && r.y-48 < old.y+old.h+48)
                    throw std::runtime_error("Overlapping foliage gutters");
            g.rects.push_back(r);
        }
        groups.push_back(std::move(g));
    }
    return groups;
}
std::filesystem::path TexturePath(const std::filesystem::path& root, const Json& page, const std::string& role)
{
    const std::filesystem::path relative(page.at(role).get<std::string>());
    if (relative.is_absolute()) throw std::runtime_error("Absolute environment source path");
    for (const auto& part : relative) if (part == "..") throw std::runtime_error("Environment source path escapes pack");
    return root / relative;
}
std::string OutputName(const rd::EnvironmentTexture& texture)
{
    return "environment_" + std::string(texture.name) + ".dds";
}
void ValidatePngRole(const std::filesystem::path& path, const std::string& role)
{
    // Check PNG IHDR, including precision before WIC conversion.
    std::array<unsigned char, 26> header{};
    std::ifstream f(asset_pipeline::NativeFilePath(path), std::ios::binary); f.read(reinterpret_cast<char*>(header.data()), header.size());
    const std::array<unsigned char, 8> signature{137,80,78,71,13,10,26,10};
    if (!f || !std::equal(signature.begin(), signature.end(), header.begin()) ||
        (role == "height" && (header[24] != 16 || header[25] != 0)) ||
        ((role == "normal" || role == "detail_normal") && (header[24] != 8 || header[25] != 2)))
        throw std::runtime_error("Invalid environment PNG role/precision: " + path.string());
}
std::vector<Pixel> Load(const std::filesystem::path& path, const std::string& role, int edge = 2048)
{
    ValidatePngRole(path, role);
    DirectX::ScratchImage source, converted;
    DirectX::TexMetadata metadata{};
    Check(DirectX::LoadFromWICFile(asset_pipeline::NativeFilePath(path).c_str(), DirectX::WIC_FLAGS_IGNORE_SRGB, &metadata, source), "Load " + path.string());
    if (metadata.width != static_cast<size_t>(edge) || metadata.height != static_cast<size_t>(edge)) throw std::runtime_error("Environment PNG has unexpected dimensions: " + path.string());
    Check(DirectX::Convert(source.GetImages(), source.GetImageCount(), metadata, DXGI_FORMAT_R32G32B32A32_FLOAT,
        DirectX::TEX_FILTER_DEFAULT, 0, converted), "Convert " + path.string());
    std::vector<Pixel> pixels(static_cast<size_t>(edge)*edge);
    const auto* image = converted.GetImage(0,0,0);
    for (int y=0; y<edge; ++y) std::memcpy(pixels.data()+static_cast<size_t>(y)*edge, image->pixels+static_cast<size_t>(y)*image->rowPitch, static_cast<size_t>(edge)*sizeof(Pixel));
    return pixels;
}
class DecodedImageCache
{
public:
    const std::vector<Pixel>& Get(const std::filesystem::path& path, const std::string& role, int edge = 2048)
    {
        const auto key=path.lexically_normal().generic_string()+"#"+hs::asset_pipeline::Sha256File(path)+
            "#"+role+"#"+std::to_string(edge)+"#rgba32-ignore-srgb-wic-directxtex-v1";
        auto found=images_.find(key);
        if(found==images_.end()) {
            constexpr size_t max_images=3; // One role plus its optional normal and alpha inputs.
            if(images_.size()==max_images) images_.erase(order_.front()),order_.pop_front();
            order_.push_back(key);
            found=images_.emplace(key,Load(path,role,edge)).first;
        } else {
            ValidatePngRole(path, role);
            order_.remove(key);
            order_.push_back(key);
        }
        return found->second;
    }
    size_t CoveredAlphaCount(const std::vector<Pixel>& alpha,const Rect& rect)
    {
        const auto owner=std::ranges::find_if(images_,[&](const auto &entry) { return &entry.second==&alpha; });
        if(owner==images_.end()) throw std::runtime_error("Alpha image is not owned by its decode cache");
        const auto key=owner->first+"#"+std::to_string(rect.page)+"#"+
            std::to_string(rect.x)+"#"+std::to_string(rect.y)+"#"+std::to_string(rect.w)+"#"+std::to_string(rect.h)+"#alpha-ge-half-v1";
        if(const auto found=coverage_counts_.find(key);found!=coverage_counts_.end()) return found->second;
        size_t covered=0;
        for(int y=rect.y;y<rect.y+rect.h;++y)
            for(int x=rect.x;x<rect.x+rect.w;++x)
                if(alpha[static_cast<size_t>(y)*2048+x].a>=.5f) ++covered;
        coverage_counts_.emplace(key,covered);
        return covered;
    }
private:
    std::map<std::string,std::vector<Pixel>> images_;
    std::list<std::string> order_;
    std::map<std::string,size_t> coverage_counts_;
};
float Linear(float x) { return x <= .04045f ? x/12.92f : std::pow((x+.055f)/1.055f,2.4f); }
float Srgb(float x) { return x <= .0031308f ? x*12.92f : 1.055f*std::pow(x,1.f/2.4f)-.055f; }
float Length(const Pixel& p) { return std::sqrt(p.r*p.r+p.g*p.g+p.b*p.b); }
Pixel Average(const std::vector<Pixel>& src, int stride, int x0,int y0,int x1,int y1, bool normal, bool color, const std::vector<Pixel>* mask = nullptr)
{
    Pixel p{}; float weightSum=0;
    for(int y=y0;y<y1;++y) for(int x=x0;x<x1;++x) {
        auto s=src[static_cast<size_t>(y)*stride+x];
        if(normal) { s.r=s.r*2-1; s.g=s.g*2-1; s.b=s.b*2-1; }
        if(color) { s.r=Linear(s.r);s.g=Linear(s.g);s.b=Linear(s.b); }
        const float weight=mask?(*mask)[static_cast<size_t>(y)*stride+x].a:1.f;
        p.r+=s.r*weight;p.g+=s.g*weight;p.b+=s.b*weight;p.a+=s.a*weight;weightSum+=weight;
    }
    const float n=std::max(weightSum,1e-8f);
    p.r/=n;p.g/=n;p.b/=n;p.a/=n;
    return p;
}
void Encode(Pixel& p, bool normal, bool color)
{
    if(normal) { const float length=Length(p); if(length>1e-8f) {p.r/=length;p.g/=length;p.b/=length;} else {p.r=0;p.g=0;p.b=1;} p.r=p.r*.5f+.5f;p.g=p.g*.5f+.5f;p.b=p.b*.5f+.5f; }
    if(color) {p.r=Srgb(p.r);p.g=Srgb(p.g);p.b=Srgb(p.b);}
}
float RoughnessAA(float roughness,float r)
{
    if(r>=.9999f) return roughness;
    const float k=(3*r-r*r*r)/std::max(1-r*r,1e-5f);
    return std::clamp(std::sqrt(roughness*roughness+1/std::max(k,1e-5f)),0.f,1.f);
}
RoleGroup FindRoleGroup(const Json& manifest, const std::string& name, const std::string& role)
{
    const auto* texture = rd::FindEnvironmentTexture(name, role);
    if (role.empty() || !texture) throw std::runtime_error("Unknown environment texture group/role: " + name + "/" + role);
    for (auto& group : Groups(manifest)) {
        if (group.name != name) continue;
        if (group.pages.size() != texture->description.array_size)
            throw std::runtime_error("Environment " + name + " has " + std::to_string(group.pages.size()) +
                                     " slices; RenderData expects " + std::to_string(texture->description.array_size));
        return {std::move(group), texture};
    }
    throw std::runtime_error("Environment manifest has no " + name + " group");
}
void CookRole(const std::filesystem::path& root,const std::filesystem::path& output,const RoleGroup& role_group,const std::string& role,ID3D11Device* device,DecodedImageCache& decoded)
{
    const auto& group=role_group.group;
    const auto& shape=role_group.texture->description;
    const bool normal=role=="normal"||role=="detail_normal", color=role=="base_color";
    const bool rough=role=="surface_ra"||role=="roughness";
    const int edge=static_cast<int>(shape.width);
    const int mips=static_cast<int>(shape.mip_count);
    DirectX::ScratchImage array;
    Check(array.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM,edge,edge,group.pages.size(),mips),"Allocate environment array");
    std::memset(array.GetPixels(),0,array.GetPixelsSize());
    for(size_t page=0;page<group.pages.size();++page) {
        const auto load=[&](const std::string& requested_role)->const std::vector<Pixel>& {
            const auto path=TexturePath(root,group.pages[page],requested_role);
            return decoded.Get(path,requested_role,edge);
        };
        const auto& source=load(role);
        const auto* normals=rough?&load("normal"):nullptr;
        const auto* alpha=group.foliage?&load("base_color"):nullptr;
        std::vector<Rect> rects;
        if(group.foliage) {for(const auto& r:group.rects) if(r.page==static_cast<int>(page)) rects.push_back(r);}
        else rects.push_back(Rect{0,0,0,edge,edge});
        for(int mip=0;mip<mips;++mip) {
            const int step=1<<mip, size=edge/step;
            const auto* target=array.GetImage(mip,page,0);
            for(const auto& rect:rects) {
                const int left=rect.x/step,top=rect.y/step,right=(rect.x+rect.w+step-1)/step,bottom=(rect.y+rect.h+step-1)/step;
                const int gutter=group.foliage?(48+step-1)/step:0;
                const int gl=std::max(0,left-gutter),gt=std::max(0,top-gutter),gr=std::min(size,right+gutter),gb=std::min(size,bottom+gutter),w=gr-gl,h=gb-gt;
                std::vector<Pixel> pixels(static_cast<size_t>(w)*h);
                std::vector<int> nearest(group.foliage?pixels.size():0,-1);
                std::queue<int> queue;
                for(int y=top;y<bottom;++y) for(int x=left;x<right;++x) {
                    const int x0=std::max(x*step,rect.x),y0=std::max(y*step,rect.y),x1=std::min((x+1)*step,rect.x+rect.w),y1=std::min((y+1)*step,rect.y+rect.h);
                    auto p=Average(source,edge,x0,y0,x1,y1,normal,color,alpha);
                    if(rough&&mip>0) p.r=RoughnessAA(p.r,Length(Average(*normals,edge,x0,y0,x1,y1,true,false,alpha)));
                    Encode(p,normal,color);
                    if(group.foliage) p.a=Average(*alpha,edge,x0,y0,x1,y1,false,false).a;
                    const int index=(y-gt)*w+x-gl; pixels[index]=p;
                    if(group.foliage&&p.a>0.f) {nearest[index]=index;queue.push(index);}
                }
                // Coverage is measured per entry; a scale is fitted before alpha quantization.
                if(group.foliage&&mip>0) {
                    const size_t covered=decoded.CoveredAlphaCount(*alpha,rect);
                    const float goal=static_cast<float>(covered)/(rect.w*rect.h);
                    float lo=0,hi=16;
                    for(int iteration=0;iteration<20;++iteration) {
                        const float scale=(lo+hi)*.5f;size_t count=0;
                        for(int y=top;y<bottom;++y) for(int x=left;x<right;++x) if(pixels[(y-gt)*w+x-gl].a*scale>=.5f) ++count;
                        if(static_cast<float>(count)/((right-left)*(bottom-top))<goal) lo=scale;else hi=scale;
                    }
                    for(auto& p:pixels) p.a=std::clamp(p.a*(lo+hi)*.5f,0.f,1.f);
                }
                // Multi-source flood fill dilates all material channels, retaining zero gutter alpha.
                while(!queue.empty()) {
                    const int i=queue.front();queue.pop();
                    const std::array<int,4> adjacent{i%w?i-1:-1,i%w+1<w?i+1:-1,i>=w?i-w:-1,i+w<w*h?i+w:-1};
                    for(int next:adjacent) if(next>=0&&nearest[next]<0) {nearest[next]=nearest[i];queue.push(next);}
                }
                for(int y=gt;y<gb;++y) for(int x=gl;x<gr;++x) {
                    const int i=(y-gt)*w+x-gl;auto p=pixels[i];
                    if(p.a==0&&nearest[i]>=0) {const auto n=pixels[nearest[i]];p.r=n.r;p.g=n.g;p.b=n.b;}
                    auto* dst=target->pixels+static_cast<size_t>(y)*target->rowPitch+x*4;
                    const auto byte=[](float v){return static_cast<uint8_t>(std::lround(std::clamp(v,0.f,1.f)*255));};
                    dst[0]=byte(p.r);dst[1]=byte(p.g);dst[2]=byte(p.b);dst[3]=byte(p.a);
                }
            }
        }
    }
    const auto format=static_cast<DXGI_FORMAT>(shape.format);
    // Values are already encoded as sRGB: tag the input to avoid a second conversion.
    if(color) array.OverrideFormat(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
    DirectX::ScratchImage compressed;
    if (color&&device)
        Check(DirectX::Compress(device,array.GetImages(),array.GetImageCount(),array.GetMetadata(),format,DirectX::TEX_COMPRESS_DEFAULT,1.f,compressed),"GPU compress environment "+group.name+" "+role);
    else
        Check(DirectX::Compress(array.GetImages(),array.GetImageCount(),array.GetMetadata(),format,DirectX::TEX_COMPRESS_PARALLEL,.5f,compressed),"CPU compress environment "+group.name+" "+role);
    const auto path=output/OutputName(*role_group.texture);
    Check(DirectX::SaveToDDSFile(compressed.GetImages(),compressed.GetImageCount(),compressed.GetMetadata(),DirectX::DDS_FLAGS_FORCE_DX10_EXT,asset_pipeline::NativeFilePath(path).c_str()),"Save "+path.string());
}
}
std::vector<std::filesystem::path> EnvironmentTextureRoleInputs(
    const std::filesystem::path& source, const std::string& group_name, const std::string& role)
{
    const auto group=FindRoleGroup(Read(source),group_name,role).group;
    std::set<std::filesystem::path> paths{source/"project_hs_environment_materials_v9_LEAN.json",
                                          source/"baked_materials.json"};
    for(const auto& page:group.pages) {
        paths.insert(TexturePath(source,page,role));
        if(role=="surface_ra"||role=="roughness") paths.insert(TexturePath(source,page,"normal"));
        if(group.foliage) paths.insert(TexturePath(source,page,"base_color"));
    }
    return {paths.begin(),paths.end()};
}
std::string EnvironmentTextureRoleProduct(
    const std::filesystem::path& source, const std::string& group_name, const std::string& role)
{
    return OutputName(*FindRoleGroup(Read(source),group_name,role).texture);
}
void CookEnvironmentTextureRole(const std::filesystem::path& source, const std::string& group_name,
                                const std::string& role, const std::filesystem::path& output,
                                ID3D11Device* device)
{
    DecodedImageCache decoded;
    CookRole(source,output,FindRoleGroup(Read(source),group_name,role),role,device,decoded);
}
}
