#include <hs/render_data/geometry_package.hpp>
#include <hs/render_data/geometry_descriptor.hpp>
#include <hs/render_data/material_descriptor.hpp>
#include <hs/core/cooked_format.hpp>
#include "render_asset_format_internal.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace hs::render_data
{
namespace
{
void Require(bool ok, std::string_view why)
{ if (!ok) throw std::runtime_error("geometry package: " + std::string(why)); }
void Put(std::span<std::byte> b, std::size_t o, std::uint32_t v, std::size_t n = 4)
{ Require(o <= b.size() && n <= b.size()-o, "write range"); for (std::size_t i=0;i<n;++i) b[o+i]=std::byte((v>>(i*8))&255); }
std::uint32_t Get(std::span<const std::byte> b, std::size_t o, std::size_t n=4)
{ Require(o<=b.size() && n<=b.size()-o,"read range"); std::uint32_t v=0; for(std::size_t i=0;i<n;++i)v|=std::uint32_t(std::to_integer<unsigned>(b[o+i]))<<(i*8); return v; }
void PF(std::span<std::byte> b,std::size_t o,float v){Put(b,o,std::bit_cast<std::uint32_t>(v));}
float GF(std::span<const std::byte>b,std::size_t o){return std::bit_cast<float>(Get(b,o));}
bool Range(std::uint32_t first,std::uint32_t count,std::size_t size){return first<=size && count<=size-first;}
void Bounds(const GeometryBounds& b)
{
    for(std::size_t i=0;i<3;++i)Require(std::isfinite(b.minimum[i]) && std::isfinite(b.maximum[i]) && b.minimum[i]<=b.maximum[i],"invalid AABB");
    for(float v:b.sphere)Require(std::isfinite(v),"nonfinite sphere");
    Require(b.sphere[3]>=0,"negative sphere radius");
}
void Encloses(const std::array<float,4>& s,const ExpandedVertex& v)
{ double d=0;for(std::size_t k=0;k<3;++k){double q=double(v.position[k])-s[k];d+=q*q;}Require(std::sqrt(d)<=double(s[3]),"sphere excludes referenced vertex"); }
GeometryBounds PayloadBounds(std::span<const ExpandedVertex> vertices)
{
    Require(!vertices.empty(), "empty page bounds input");
    GeometryBounds bounds;bounds.minimum=bounds.maximum=vertices.front().position;
    for(const auto&vertex:vertices)for(std::size_t lane=0;lane<3;++lane)
    {bounds.minimum[lane]=std::min(bounds.minimum[lane],vertex.position[lane]);bounds.maximum[lane]=std::max(bounds.maximum[lane],vertex.position[lane]);}
    for(std::size_t lane=0;lane<3;++lane)bounds.sphere[lane]=static_cast<float>((double(bounds.minimum[lane])+bounds.maximum[lane])*0.5);
    double radius=0;
    for(const auto&vertex:vertices){double squared=0;for(std::size_t lane=0;lane<3;++lane){const double delta=double(vertex.position[lane])-bounds.sphere[lane];squared+=delta*delta;}radius=std::max(radius,std::sqrt(squared));}
    Require(std::isfinite(radius) && radius<=std::numeric_limits<float>::max(),"unrepresentable page sphere");
    bounds.sphere[3]=static_cast<float>(radius);
    if(radius>0)bounds.sphere[3]=std::nextafter(bounds.sphere[3],std::numeric_limits<float>::infinity());
    Bounds(bounds);return bounds;
}
void Shape(const GeometryMetadata& m)
{
    Require((m.abi==kGeometryAbi || m.abi==kLegacyGeometryAbi) && !(m.flags&~7u) &&
        (m.error_method_abi==kGeometryErrorMethodAbi ||
         ((m.flags&kGeometryFlagSkinned) && m.lod>0 && m.error_method_abi==kSkinnedPoseErrorMethodAbi)),
        "unsupported geometry ABI/flags/error method");
    Require(m.vertex_count>0 && m.vertex_count<=kMaxGeometryVertices && m.index_count>0 && m.index_count<=kMaxGeometryIndices && m.index_count%3==0 && m.vertex_count<=m.index_count && m.submesh_count>0 && m.submesh_count<=m.index_count/3 && m.meshlet_count>0 && m.meshlet_count<=m.index_count/3 && m.vertex_ref_count>0 && m.vertex_ref_count<=m.index_count && m.max_material_index<=65535,"invalid geometry counts");
    Require(std::isfinite(m.geometric_error) && m.geometric_error>=0 && m.lod<=2 && (m.lod!=0 || m.geometric_error==0),"invalid LOD error");
    Require((m.flags&kGeometryFlagSkinned)==0 ||
        (m.fallback_dependency_index==kNoGeometryDependency &&
         m.terminal_fallback_dependency_index==kNoGeometryDependency &&
         (m.lod==0 || m.error_method_abi==kSkinnedPoseErrorMethodAbi)),
        "invalid skinned LOD/error certificate");
    Bounds(m.bounds);
}
void Dependencies(const GeometryMetadata& m,std::span<const std::string>d,std::string_view id)
{
    Require(m.page_dependency_index<d.size(),"missing geometry page dependency");
    const auto& page=d[m.page_dependency_index];
    Require(page.starts_with("render/geometry/") && page.ends_with(".rpage"),"invalid geometry page product");
    if(!id.empty())
    {
        Require(id.starts_with("render/") && id.ends_with(".rpkg"),"invalid metadata product");
        const auto stem=std::string(id.substr(7,id.size()-7-5));
        Require(page=="render/geometry/"+stem+".rpage","geometry page does not match metadata");
        const auto base=m.lod==0?stem:stem.substr(0,stem.size()-5);
        Require(m.lod==0 || stem.ends_with("_lod"+std::to_string(m.lod)),"LOD product suffix mismatch");
        if(!(m.flags&kGeometryFlagSkinned))
        {
            const auto check=[&](std::uint16_t index,unsigned lod){Require(index<d.size() && d[index]=="render/"+base+"_lod"+std::to_string(lod)+".rpkg","invalid fallback product");};
            if(m.lod<2){check(m.fallback_dependency_index,m.lod+1);check(m.terminal_fallback_dependency_index,2);}
            else Require(m.fallback_dependency_index==kNoGeometryDependency && m.terminal_fallback_dependency_index==kNoGeometryDependency,"terminal LOD has fallback");
        }
    }
    for(auto index:{m.fallback_dependency_index,m.terminal_fallback_dependency_index})
        Require(index==kNoGeometryDependency || (index<d.size() && index!=m.page_dependency_index && d[index].starts_with("render/") && d[index].ends_with(".rpkg")),"invalid fallback dependency");
}
std::vector<std::byte> Words(std::span<const std::uint32_t> values)
{
    static_assert(std::endian::native == std::endian::little && sizeof(std::uint32_t) == 4);
    const auto bytes = std::as_bytes(values);
    return {bytes.begin(), bytes.end()};
}
std::vector<std::uint32_t> ReadWords(std::span<const std::byte>b)
{
    std::vector<std::uint32_t> words(b.size() / sizeof(std::uint32_t));
    if (!words.empty()) std::memcpy(words.data(), b.data(), words.size() * sizeof(std::uint32_t));
    return words;
}
}
std::vector<std::byte> EncodeGeometryMetadata(const GeometryMetadata&m,std::span<const std::string>d,std::string_view id)
{
    Shape(m);Dependencies(m,d,id);std::vector<std::byte>b(96);
    const std::array words{m.abi,m.flags,m.vertex_count,m.index_count,m.submesh_count,m.meshlet_count,m.vertex_ref_count,m.max_material_index};
    for(std::size_t i=0;i<words.size();++i)Put(b,i*4,words[i]);
    Put(b,32,m.page_dependency_index,2);Put(b,34,m.fallback_dependency_index,2);Put(b,36,m.lod,2);Put(b,38,m.terminal_fallback_dependency_index,2);
    for(std::size_t i=0;i<3;++i){PF(b,40+i*4,m.bounds.minimum[i]);PF(b,52+i*4,m.bounds.maximum[i]);}
    for(std::size_t i=0;i<4;++i)PF(b,64+i*4,m.bounds.sphere[i]);PF(b,80,m.geometric_error);Put(b,84,m.error_method_abi);return b;
}
GeometryMetadata DecodeGeometryMetadata(std::span<const std::byte>b,std::span<const std::string>d,std::string_view id)
{
    Require(b.size()==96 && Get(b,88)==0 && Get(b,92)==0,"invalid metadata size/reserved");GeometryMetadata m;
    m.abi=Get(b,0);m.flags=Get(b,4);m.vertex_count=Get(b,8);m.index_count=Get(b,12);m.submesh_count=Get(b,16);m.meshlet_count=Get(b,20);m.vertex_ref_count=Get(b,24);m.max_material_index=Get(b,28);
    m.page_dependency_index=std::uint16_t(Get(b,32,2));m.fallback_dependency_index=std::uint16_t(Get(b,34,2));m.lod=std::uint16_t(Get(b,36,2));m.terminal_fallback_dependency_index=std::uint16_t(Get(b,38,2));
    for(std::size_t i=0;i<3;++i){m.bounds.minimum[i]=GF(b,40+i*4);m.bounds.maximum[i]=GF(b,52+i*4);}for(std::size_t i=0;i<4;++i)m.bounds.sphere[i]=GF(b,64+i*4);m.geometric_error=GF(b,80);m.error_method_abi=Get(b,84);Shape(m);Dependencies(m,d,id);return m;
}
std::vector<std::byte> EncodeGeometryMaterialReference(std::uint16_t index,
    std::span<const std::string> dependencies)
{
    Require(index<dependencies.size()&&IsMaterialDescriptorProduct(dependencies[index]),
        "material reference does not name a canonical material product");
    std::vector<std::byte> bytes(kGeometryMaterialReferenceStride);Put(bytes,0,index,2);return bytes;
}
std::uint16_t DecodeGeometryMaterialReference(std::span<const std::byte> bytes,
    std::span<const std::string> dependencies)
{
    Require(bytes.size()==kGeometryMaterialReferenceStride&&Get(bytes,2,2)==0,
        "invalid geometry material reference size/reserved");
    const auto index=static_cast<std::uint16_t>(Get(bytes,0,2));
    Require(index<dependencies.size()&&IsMaterialDescriptorProduct(dependencies[index]),
        "geometry material reference does not name a canonical material product");
    return index;
}
namespace
{
void ValidateGeometryTopology(const GeometryData&g)
{
    Require(g.vertices.size()<=kMaxGeometryVertices && g.indices.size()<=kMaxGeometryIndices &&
            g.submeshes.size()<=kMaxGeometryIndices/3 && g.meshlets.size()<=kMaxGeometryIndices/3 &&
            g.meshlet_vertex_refs.size()<=kMaxGeometryIndices && g.meshlet_triangles.size()<=kMaxGeometryIndices/3 &&
            g.canonical_primitive_remap.size()<=kMaxGeometryIndices/3,"geometry allocation cap");
    GeometryMetadata m;m.flags=g.flags;m.vertex_count=static_cast<std::uint32_t>(g.vertices.size());m.index_count=static_cast<std::uint32_t>(g.indices.size());m.submesh_count=static_cast<std::uint32_t>(g.submeshes.size());m.meshlet_count=static_cast<std::uint32_t>(g.meshlets.size());m.vertex_ref_count=static_cast<std::uint32_t>(g.meshlet_vertex_refs.size());m.bounds=g.bounds;Shape(m);
    Require(g.meshlet_triangles.size()==g.indices.size()/3 && g.canonical_primitive_remap.size()==g.meshlet_triangles.size(),"primitive component counts disagree");
    std::vector<bool>used(g.vertices.size()),seen(g.indices.size()/3);
    for(auto index:g.indices){Require(index<g.vertices.size(),"canonical index range");used[index]=true;}
    Require(std::ranges::all_of(used,[](bool v){return v;}),"unreferenced unique vertex");
    for(const auto&v:g.vertices){for(std::size_t k=0;k<3;++k)Require(v.position[k]>=g.bounds.minimum[k] && v.position[k]<=g.bounds.maximum[k],"AABB excludes vertex");Encloses(g.bounds.sphere,v);}
    std::uint32_t next_index=0,next_meshlet=0,next_ref=0,next_tri=0;
    for(std::size_t s=0;s<g.submeshes.size();++s)
    {
        const auto&run=g.submeshes[s];Require(run.first_index==next_index && run.index_count>0 && run.index_count%3==0 && Range(run.first_index,run.index_count,g.indices.size()) && run.first_meshlet==next_meshlet && run.meshlet_count>0 && Range(run.first_meshlet,run.meshlet_count,g.meshlets.size()) && run.material_index<=65535,"invalid material run");
        if(s)Require(g.submeshes[s-1].material_index!=run.material_index,"adjacent material runs must be merged");
        for(std::uint32_t i=run.first_index;i<run.first_index+run.index_count;++i)Require(g.vertices[g.indices[i]].material_index==run.material_index,"mixed canonical material run");
        for(std::uint32_t j=run.first_meshlet;j<run.first_meshlet+run.meshlet_count;++j)
        {
            const auto&cl=g.meshlets[j];Require(cl.submesh_index==s && cl.first_vertex_ref==next_ref && cl.first_triangle==next_tri && cl.vertex_ref_count>0 && cl.vertex_ref_count<=64 && cl.triangle_count>0 && cl.triangle_count<=124 && Range(cl.first_vertex_ref,cl.vertex_ref_count,g.meshlet_vertex_refs.size()) && Range(cl.first_triangle,cl.triangle_count,g.meshlet_triangles.size()) && !(cl.flags&~kGeometryMeshletConeValid),"invalid meshlet range");
            for(float v:cl.sphere)Require(std::isfinite(v),"nonfinite meshlet sphere");Require(cl.sphere[3]>=0,"negative meshlet radius");for(float v:cl.cone)Require(std::isfinite(v),"nonfinite cone");
            if(cl.flags&kGeometryMeshletConeValid){double n=0;for(std::size_t k=0;k<3;++k)n+=double(cl.cone[k])*cl.cone[k];Require(g.flags==0 && std::abs(n-1)<=0.001 && cl.cone[3]>=0 && cl.cone[3]<1,"invalid culling cone");}
            else Require(cl.cone==std::array<float,4>{0,0,0,1},"disabled cone payload must be canonical");
            for(std::uint32_t k=0;k<cl.vertex_ref_count;++k){auto v=g.meshlet_vertex_refs[cl.first_vertex_ref+k];Require(v<g.vertices.size() && g.vertices[v].material_index==run.material_index,"meshlet vertex/material range");Encloses(cl.sphere,g.vertices[v]);}
            for(std::uint32_t k=0;k<cl.triangle_count;++k)
            {
                const auto t=cl.first_triangle+k,p=g.canonical_primitive_remap[t],packed=g.meshlet_triangles[t];Require((packed>>24)==0 && p<seen.size() && !seen[p] && p*3>=run.first_index && p*3<run.first_index+run.index_count,"invalid primitive remap");seen[p]=true;
                for(std::size_t c=0;c<3;++c){auto local=(packed>>(c*8))&255;Require(local<cl.vertex_ref_count && g.meshlet_vertex_refs[cl.first_vertex_ref+local]==g.indices[p*3+c],"oriented primitive remap mismatch");}
                if(cl.flags&kGeometryMeshletConeValid)
                {
                    const auto&a=g.vertices[g.indices[p*3]].position;const auto&b=g.vertices[g.indices[p*3+1]].position;const auto&c=g.vertices[g.indices[p*3+2]].position;
                    const std::array<double,3>x{double(b[0])-a[0],double(b[1])-a[1],double(b[2])-a[2]},y{double(c[0])-a[0],double(c[1])-a[1],double(c[2])-a[2]};
                    const std::array n{x[1]*y[2]-x[2]*y[1],x[2]*y[0]-x[0]*y[2],x[0]*y[1]-x[1]*y[0]};
                    Require(n[0]*n[0]+n[1]*n[1]+n[2]*n[2]>0,"degenerate primitive has culling cone");
                }
            }
            next_ref+=cl.vertex_ref_count;next_tri+=cl.triangle_count;
        }
        next_index+=run.index_count;next_meshlet+=run.meshlet_count;
    }
    Require(next_index==g.indices.size() && next_meshlet==g.meshlets.size() && next_ref==g.meshlet_vertex_refs.size() && next_tri==g.meshlet_triangles.size() && std::ranges::all_of(seen,[](bool v){return v;}),"geometry ranges do not cover components");
}
void ValidateGeometryMetadataMatch(const GeometryMetadata&m,const GeometryData&g)
{
    std::uint32_t max_material=0;for(const auto&v:g.vertices)max_material=std::max(max_material,std::uint32_t(v.material_index));
    Require(m.flags==g.flags && m.vertex_count==g.vertices.size() && m.index_count==g.indices.size() && m.submesh_count==g.submeshes.size() && m.meshlet_count==g.meshlets.size() && m.vertex_ref_count==g.meshlet_vertex_refs.size() && m.max_material_index==max_material && m.bounds.minimum==g.bounds.minimum && m.bounds.maximum==g.bounds.maximum && m.bounds.sphere==g.bounds.sphere,"page disagrees with metadata");
}
} // namespace
void ValidateGeometryData(const GeometryData&g)
{
    ValidateExpandedVertices(g.vertices);
    ValidateGeometryTopology(g);
}
void ValidateGeometryPage(const GeometryMetadata&m,const GeometryData&g)
{
    Shape(m);ValidateGeometryData(g);
    Require(g.vertex_wire_version==(m.abi==kLegacyGeometryAbi
            ? kLegacyExpandedVertexWireVersion : kExpandedVertexWireVersion) &&
            (m.abi!=kLegacyGeometryAbi || std::ranges::all_of(g.vertices,
                [](const ExpandedVertex &vertex) { return vertex.optical_component_id==0; })),
        "geometry metadata and vertex optical component ABI disagree");
    ValidateGeometryMetadataMatch(m,g);
}
std::vector<std::byte> BuildGeometryPage(AssetId id,std::span<const std::string>d,const GeometryData&g)
{
    Require(g.vertex_wire_version==kExpandedVertexWireVersion,
        "new geometry pages require optical component vertex ABI");
    ValidateGeometryTopology(g);
    const auto indices=Words(g.indices),refs=Words(g.meshlet_vertex_refs),triangles=Words(g.meshlet_triangles),remap=Words(g.canonical_primitive_remap);
    std::vector<std::byte>submeshes(g.submeshes.size()*20),meshlets(g.meshlets.size()*64);
    for(std::size_t i=0;i<g.submeshes.size();++i){const auto&s=g.submeshes[i];const std::array w{s.first_index,s.index_count,s.first_meshlet,s.meshlet_count,s.material_index};for(std::size_t k=0;k<5;++k)Put(submeshes,i*20+k*4,w[k]);}
    for(std::size_t i=0;i<g.meshlets.size();++i){const auto&m=g.meshlets[i];const std::array w{m.first_vertex_ref,m.vertex_ref_count,m.first_triangle,m.triangle_count,m.submesh_index};for(std::size_t k=0;k<5;++k)Put(meshlets,i*64+k*4,w[k]);for(std::size_t k=0;k<4;++k){PF(meshlets,i*64+20+k*4,m.sphere[k]);PF(meshlets,i*64+36+k*4,m.cone[k]);}Put(meshlets,i*64+52,m.flags);}
    const std::array chunks{ChunkSource{15,1,true,indices,g.indices.size(),4},ChunkSource{16,1,true,submeshes,g.submeshes.size(),20},ChunkSource{17,1,true,meshlets,g.meshlets.size(),64},ChunkSource{18,1,true,refs,g.meshlet_vertex_refs.size(),4},ChunkSource{19,1,true,triangles,g.meshlet_triangles.size(),4},ChunkSource{20,1,true,remap,g.canonical_primitive_remap.size(),4}};
    return BuildPackageWithTypedGeometryVertices(id,d,chunks,g.vertices);
}
namespace
{
GeometryData UnpackGeometryPage(const PackageView&p,std::uint32_t flags)
{
    Require(!(flags&~7u),"unsupported geometry page flags");Require(p.chunks.size()==7,"unexpected geometry page chunks");std::array<const ChunkView*,21>c{};for(const auto&v:p.chunks){auto type=static_cast<std::uint32_t>(v.type);Require(type>=14 && type<=20 && v.required && (type==14 ? (v.version==1 || v.version==2) : v.version==1),"unsupported geometry page component");c[type]=&v;}for(unsigned t=14;t<=20;++t)Require(c[t]!=nullptr,"missing geometry component");
    Require(c[19]->count==c[15]->count/3 && c[20]->count==c[15]->count/3,"page component count mismatch");GeometryData g;g.flags=flags;g.vertex_wire_version=c[14]->version;g.vertices=DecodeExpandedVertices(c[14]->bytes,c[14]->version);g.indices=ReadWords(c[15]->bytes);g.meshlet_vertex_refs=ReadWords(c[18]->bytes);g.meshlet_triangles=ReadWords(c[19]->bytes);g.canonical_primitive_remap=ReadWords(c[20]->bytes);
    for(std::size_t i=0;i<c[16]->count;++i){auto s=c[16]->bytes.subspan(i*20,20);g.submeshes.push_back({Get(s,0),Get(s,4),Get(s,8),Get(s,12),Get(s,16)});}
    for(std::size_t i=0;i<c[17]->count;++i){auto s=c[17]->bytes.subspan(i*64,64);Require(Get(s,56)==0 && Get(s,60)==0,"meshlet reserved fields");GeometryMeshlet cl;cl.first_vertex_ref=Get(s,0);cl.vertex_ref_count=Get(s,4);cl.first_triangle=Get(s,8);cl.triangle_count=Get(s,12);cl.submesh_index=Get(s,16);for(std::size_t k=0;k<4;++k){cl.sphere[k]=GF(s,20+k*4);cl.cone[k]=GF(s,36+k*4);}cl.flags=Get(s,52);g.meshlets.push_back(cl);}return g;
}
} // namespace
GeometryData DecodeGeometryPagePayload(std::span<const std::byte>b,AssetId id,std::uint32_t flags)
{
    return PrepareGeometryPagePayload(b,id,flags).geometry;
}
GeometryData DecodeGeometryPagePayload(const PackageView &package, std::uint32_t flags)
{
    auto geometry = UnpackGeometryPage(package, flags);
    geometry.bounds = PayloadBounds(geometry.vertices);
    ValidateGeometryTopology(geometry);
    return geometry;
}
PreparedGeometryPage PrepareGeometryPagePayload(std::span<const std::byte>b,AssetId id,std::uint32_t flags)
{
    PreparedGeometryPage prepared;
    prepared.package=ReadPackage(b,id,PackageReadMode::GeometryDecoderValidatesVertices);
    prepared.geometry=DecodeGeometryPagePayload(prepared.package,flags);
    return prepared;
}
PreparedGeometryPage PrepareGeometryPage(std::span<const std::byte>b,AssetId id,const GeometryMetadata&m)
{
    Shape(m);
    PreparedGeometryPage prepared;
    prepared.package=ReadPackage(b,id,PackageReadMode::GeometryDecoderValidatesVertices);
    prepared.geometry=UnpackGeometryPage(prepared.package,m.flags);
    prepared.geometry.bounds=m.bounds;
    Require(prepared.geometry.vertex_wire_version==(m.abi==kLegacyGeometryAbi
            ? kLegacyExpandedVertexWireVersion : kExpandedVertexWireVersion) &&
            (m.abi!=kLegacyGeometryAbi || std::ranges::all_of(prepared.geometry.vertices,
                [](const ExpandedVertex &vertex) { return vertex.optical_component_id==0; })),
        "geometry metadata and vertex optical component ABI disagree");
    ValidateGeometryTopology(prepared.geometry);
    ValidateGeometryMetadataMatch(m,prepared.geometry);
    return prepared;
}
GeometryData DecodeGeometryPage(std::span<const std::byte>b,AssetId id,const GeometryMetadata&m)
{ return PrepareGeometryPage(b,id,m).geometry; }

namespace
{
struct OpticalComponentExtents
{
    struct Extent { std::array<float, 3> minimum, maximum; };
    std::vector<Extent> components;

    void Include(const ExpandedVertex &vertex, const GeometryBounds &page)
    {
        const auto id = vertex.optical_component_id;
        if (!id) return;
        if (id > components.size()) components.resize(id, {page.maximum, page.minimum});
        auto &box = components[id - 1];
        for (std::size_t axis = 0; axis < 3; ++axis)
        {
            box.minimum[axis] = std::min(box.minimum[axis], vertex.position[axis]);
            box.maximum[axis] = std::max(box.maximum[axis], vertex.position[axis]);
        }
    }

    std::vector<std::array<float, 3>> Ratios(const GeometryBounds &page) const
    {
        std::vector<std::array<float, 3>> ratios(components.size());
        for (std::size_t i = 0; i < components.size(); ++i)
            for (std::size_t axis = 0; axis < 3; ++axis)
            {
                const double span = double(page.maximum[axis]) - page.minimum[axis];
                const double width = double(components[i].maximum[axis]) - components[i].minimum[axis];
                if (span > 0 && width > 0) ratios[i][axis] = static_cast<float>(0.5 * width / span);
            }
        return ratios;
    }
};
}

std::vector<std::array<float, 3>> OpticalAxisRatios(const GeometryData &geometry)
{
    OpticalComponentExtents extents;
    for (const auto &vertex : geometry.vertices) extents.Include(vertex, geometry.bounds);
    return extents.Ratios(geometry.bounds);
}

GeometryDescriptorStorage CompileGeometryDescriptor(std::span<const std::byte> bytes,
    const PreparedGeometryPage &prepared, std::uint32_t bulk_index)
{ return CompileGeometryDescriptor(bytes, prepared.package, prepared.geometry, bulk_index); }

GeometryDescriptorStorage CompileGeometryDescriptor(std::span<const std::byte> bytes,
    const PackageView &package, const GeometryData &geometry, std::uint32_t bulk_index)
{
    GeometryDescriptorStorage descriptor;
    descriptor.asset_id = package.asset_id;
    descriptor.bulk_index = bulk_index;
    descriptor.flags = geometry.flags;
    descriptor.vertex_count = static_cast<std::uint32_t>(geometry.vertices.size());
    descriptor.index_count = static_cast<std::uint32_t>(geometry.indices.size());
    descriptor.meshlet_count = static_cast<std::uint32_t>(geometry.meshlets.size());
    descriptor.vertex_ref_count = static_cast<std::uint32_t>(geometry.meshlet_vertex_refs.size());
    descriptor.bounds = geometry.bounds;
    descriptor.submeshes = geometry.submeshes;
    for (const auto &dependency : package.dependencies)
        descriptor.dependencies.push_back(MakeAssetId(dependency));
    Require(package.chunks.size() == descriptor.chunks.size(), "descriptor requires seven geometry chunks");
    for (const auto &chunk : package.chunks)
    {
        const auto type = static_cast<std::uint32_t>(chunk.type);
        Require(type >= 14 && type <= 20, "invalid descriptor chunk type");
        const auto begin = reinterpret_cast<std::uintptr_t>(bytes.data());
        const auto address = reinterpret_cast<std::uintptr_t>(chunk.bytes.data());
        Require(address >= begin && address - begin <= bytes.size() && chunk.bytes.size() <= bytes.size() - (address - begin),
                "prepared geometry does not borrow supplied bytes");
        descriptor.chunks[type - 14] = {address - begin, chunk.bytes.size()};
    }
    OpticalComponentExtents optical;
    for (const auto &vertex : geometry.vertices)
    {
        optical.Include(vertex, geometry.bounds);
        descriptor.max_material_index = std::max(descriptor.max_material_index, std::uint32_t(vertex.material_index));
        float sum = 0.0f;
        for (std::size_t lane = 0; lane < 4; ++lane)
        {
            descriptor.max_bone_index = std::max(descriptor.max_bone_index, std::uint32_t(vertex.bone_indices[lane]));
            if (geometry.flags & kGeometryFlagSkinned)
            {
                Require(std::isfinite(vertex.bone_weights[lane]) && vertex.bone_weights[lane] >= 0.0f &&
                        vertex.bone_weights[lane] <= 1.0f, "invalid descriptor skin weight");
                sum += vertex.bone_weights[lane];
            }
        }
        if (geometry.flags & kGeometryFlagSkinned)
            Require(std::isfinite(sum) && std::abs(sum - 1.0f) <= 0.001f,
                    "invalid descriptor skin normalization");
    }
    descriptor.optical_axis_ratios = optical.Ratios(geometry.bounds);
    return descriptor;
}

void ValidateGeometryDescriptor(const GeometryDescriptor &descriptor, std::uint64_t product_bytes)
{
    Require(descriptor.optical_axis_ratios.size() <= UINT16_MAX, "invalid optical component count");
    for (const auto &axes : descriptor.optical_axis_ratios)
        for (const auto ratio : axes)
            Require(ratio >= 0 && ratio <= 0.5f, "invalid optical component semiaxis");
    Require(descriptor.payload_ready && descriptor.asset_id.value != 0 && product_bytes <= std::numeric_limits<std::size_t>::max() &&
            descriptor.max_bone_index <= UINT16_MAX && descriptor.submeshes.size() <= kMaxGeometryIndices / 3,
            "invalid geometry descriptor identity or addressability");
    GeometryMetadata metadata;
    metadata.flags = descriptor.flags;
    metadata.vertex_count = descriptor.vertex_count;
    metadata.index_count = descriptor.index_count;
    metadata.submesh_count = static_cast<std::uint32_t>(descriptor.submeshes.size());
    metadata.meshlet_count = descriptor.meshlet_count;
    metadata.vertex_ref_count = descriptor.vertex_ref_count;
    metadata.max_material_index = descriptor.max_material_index;
    metadata.bounds = descriptor.bounds;
    Shape(metadata);
    const std::array<std::uint64_t, 7> sizes{
        std::uint64_t(descriptor.vertex_count) * kExpandedVertexStride,
        std::uint64_t(descriptor.index_count) * 4,
        std::uint64_t(descriptor.submeshes.size()) * kGeometrySubmeshStride,
        std::uint64_t(descriptor.meshlet_count) * kGeometryMeshletStride,
        std::uint64_t(descriptor.vertex_ref_count) * 4,
        std::uint64_t(descriptor.index_count / 3) * 4,
        std::uint64_t(descriptor.index_count / 3) * 4};
    for (std::size_t i = 0; i < sizes.size(); ++i)
    {
        const auto &range = descriptor.chunks[i];
        Require(range.byte_count == sizes[i] && range.offset <= product_bytes && range.byte_count <= product_bytes - range.offset,
                "geometry descriptor chunk size or bounds mismatch");
    }
    std::uint32_t next_index = 0, next_meshlet = 0, max_material = 0;
    for (std::size_t i = 0; i < descriptor.submeshes.size(); ++i)
    {
        const auto &run = descriptor.submeshes[i];
        Require(run.first_index == next_index && run.index_count > 0 && run.index_count % 3 == 0 &&
                Range(run.first_index, run.index_count, descriptor.index_count) && run.first_meshlet == next_meshlet &&
                run.meshlet_count > 0 && run.meshlet_count <= run.index_count / 3 &&
                Range(run.first_meshlet, run.meshlet_count, descriptor.meshlet_count) &&
                run.material_index <= descriptor.max_material_index && (!i || descriptor.submeshes[i-1].material_index != run.material_index),
                "invalid descriptor material run");
        next_index += run.index_count;
        next_meshlet += run.meshlet_count;
        max_material = std::max(max_material, run.material_index);
    }
    Require(next_index == descriptor.index_count && next_meshlet == descriptor.meshlet_count &&
            max_material == descriptor.max_material_index, "descriptor submeshes do not cover geometry");
}

void ValidateGeometryDescriptorMetadata(const GeometryDescriptor &descriptor, const GeometryMetadata &metadata)
{
    Shape(metadata);
    Require(descriptor.flags == metadata.flags && descriptor.vertex_count == metadata.vertex_count &&
            descriptor.index_count == metadata.index_count && descriptor.submeshes.size() == metadata.submesh_count &&
            descriptor.meshlet_count == metadata.meshlet_count && descriptor.vertex_ref_count == metadata.vertex_ref_count &&
            descriptor.max_material_index == metadata.max_material_index && descriptor.bounds.minimum == metadata.bounds.minimum &&
            descriptor.bounds.maximum == metadata.bounds.maximum && descriptor.bounds.sphere == metadata.bounds.sphere,
            "geometry descriptor disagrees with metadata");
}

GeometryGpuView BindGeometryDescriptor(std::span<const std::byte> bytes, const GeometryDescriptor &descriptor)
{
    Require(descriptor.payload_ready, "geometry metadata proof cannot bind payload bytes");
    GeometryGpuView view;
    view.submeshes = descriptor.submeshes;
    for (std::size_t i = 0; i < view.chunks.size(); ++i)
    {
        const auto &range = descriptor.chunks[i];
        Require(range.offset <= bytes.size() && range.byte_count <= bytes.size() - range.offset,
                "bound geometry chunk exceeds bytes");
        view.chunks[i] = bytes.subspan(static_cast<std::size_t>(range.offset), static_cast<std::size_t>(range.byte_count));
    }
    return view;
}

std::vector<ExpandedVertex> BuildGroundSupport(std::span<const ExpandedVertex> vertices, float ground_offset)
{
    std::vector<ExpandedVertex> support;
    for (const auto &vertex : vertices)
    {
        if (vertex.position[1] > -ground_offset + 0.12f) continue;
        const auto duplicate = std::ranges::any_of(support, [&](const auto &existing) {
            return existing.position == vertex.position && existing.bone_indices == vertex.bone_indices &&
                   existing.bone_weights == vertex.bone_weights;
        });
        if (!duplicate) support.push_back(vertex);
    }
    return support;
}
} // namespace hs::render_data
