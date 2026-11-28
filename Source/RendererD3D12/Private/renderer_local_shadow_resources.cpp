#include "renderer_local_shadow_storage.hpp"

#include <cmath>

namespace hs
{
namespace
{
using local_shadow_detail::Failure;
using local_shadow_detail::IndexedCommand;
using local_shadow_detail::MeshCommand;

Result Native(std::string_view operation,HRESULT hr)
{return Failure(ErrorCode::TaskFailed,std::string(operation)+" failed (HRESULT "+std::to_string(std::int32_t(hr))+").");}
D3D12_RESOURCE_DESC Buffer(std::uint64_t bytes)
{
    D3D12_RESOURCE_DESC d{};d.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;d.Width=bytes;d.Height=1;
    d.DepthOrArraySize=1;d.MipLevels=1;d.SampleDesc.Count=1;d.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;return d;
}
Result Allocate(LocalShadowStorage &s,AllocationResource &resource,D3D12_RESOURCE_DESC desc,bool upload=false)
{
    D3D12MA::ALLOCATION_DESC ad{};ad.HeapType=upload?D3D12_HEAP_TYPE_UPLOAD:D3D12_HEAP_TYPE_DEFAULT;
    D3D12_CLEAR_VALUE clear{};clear.Format=DXGI_FORMAT_D32_FLOAT;clear.DepthStencil.Depth=0;
    const auto hr=s.allocator->CreateResource(&ad,&desc,upload?D3D12_RESOURCE_STATE_GENERIC_READ:D3D12_RESOURCE_STATE_COMMON,
        desc.Flags&D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL?&clear:nullptr,&resource.allocation,
        IID_PPV_ARGS(resource.resource.ReleaseAndGetAddressOf()));
    if(FAILED(hr))return Native("Create local shadow resource",hr);
    resource.graph_access=upload?Access::CopySource:Access::Common;
    s.allocated+=resource.allocation->GetSize();
    if(s.allocated>s.profile.byte_budget)return Failure(ErrorCode::InvalidArgument,"Local shadow native allocations exceed byte_budget.");
    return Result::Success();
}
void RawSrv(LocalShadowStorage &s,ID3D12Resource *resource,D3D12_CPU_DESCRIPTOR_HANDLE h)
{
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};d.Format=DXGI_FORMAT_R32_TYPELESS;d.ViewDimension=D3D12_SRV_DIMENSION_BUFFER;
    d.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;d.Buffer.NumElements=UINT(resource->GetDesc().Width/4);
    d.Buffer.Flags=D3D12_BUFFER_SRV_FLAG_RAW;s.device->CreateShaderResourceView(resource,&d,h);
}
void StructuredSrv(LocalShadowStorage &s,ID3D12Resource *resource,UINT stride,D3D12_CPU_DESCRIPTOR_HANDLE h)
{
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};d.ViewDimension=D3D12_SRV_DIMENSION_BUFFER;d.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Buffer.NumElements=UINT(resource->GetDesc().Width/stride);d.Buffer.StructureByteStride=stride;s.device->CreateShaderResourceView(resource,&d,h);
}
} // namespace

LocalShadowSystem::LocalShadowSystem():impl_(std::make_unique<Impl>()){}
LocalShadowSystem::~LocalShadowSystem()=default;
std::uint64_t LocalShadowCandidate::AllocatedBytes()const noexcept{return storage_?storage_->allocated:0;}
std::uint64_t LocalShadowSystem::AllocatedBytes()const noexcept{return impl_->storage?impl_->storage->allocated:0;}
LocalShadowStatus LocalShadowSystem::Status()const{return impl_->status;}
Result LocalShadowSystem::Prepare(ID3D12Device *device,D3D12MA::Allocator *allocator,const LocalShadowProfile &profile,
    LocalShadowCandidate &candidate)const
{
    candidate={};
    if(!device||!allocator||!profile.byte_budget||!profile.maximum_lights||profile.maximum_lights>64||
        profile.face_resolution<16||profile.face_resolution>4096||!profile.filter_samples||profile.filter_samples>16||
        !profile.max_casters||!profile.max_draw_groups||
        !profile.command_capacity||profile.command_capacity>=kLocalShadowPassBit||!profile.frame_slots||profile.frame_slots>16||
        !std::isfinite(profile.normal_bias_m)||profile.normal_bias_m<0||!std::isfinite(profile.depth_bias)||profile.depth_bias<0)
        return Failure(ErrorCode::InvalidArgument,"Invalid local shadow capacities/budget/bias.");
    auto s=std::make_shared<LocalShadowStorage>();s->device=device;s->allocator=allocator;s->profile=profile;
    // Raw HLSL loads use UINT byte addresses. Include the last Load4 range in
    // the proof instead of relying on the native structured-stride limit.
    const UINT64 record_bytes=UINT64(profile.maximum_lights)*sizeof(GpuLocalShadowRecord);
    if(record_bytes>UINT_MAX||record_bytes%4!=0)
        return Failure(ErrorCode::InvalidArgument,"Local shadow raw record addresses exceed the shader ABI.");
    const UINT tiles=profile.maximum_lights*6,tile_extent=profile.face_resolution+2*kLocalShadowGuard;
    s->columns=UINT(std::ceil(std::sqrt(double(tiles))));const UINT rows=(tiles+s->columns-1)/s->columns;
    if(UINT64(s->columns)*tile_extent>D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION||UINT64(rows)*tile_extent>D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)
        return Failure(ErrorCode::InvalidArgument,"Local shadow banks exceed the native texture limit.");
    s->extent={s->columns*tile_extent,rows*tile_extent};s->frames.resize(profile.frame_slots);s->cache.resize(profile.maximum_lights);
    s->draw_offset=s->record_offset+UINT64(profile.maximum_lights)*sizeof(GpuLocalShadowRecord);
    s->indexed_offset=s->draw_offset+UINT64(profile.command_capacity)*sizeof(GpuShadowDrawRecord);
    s->mesh_offset=s->indexed_offset+UINT64(profile.command_capacity)*sizeof(IndexedCommand);
    const auto upload_bytes=s->mesh_offset+UINT64(profile.command_capacity)*sizeof(MeshCommand);
    D3D12_RESOURCE_DESC bank{};bank.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;bank.Width=s->extent.width;bank.Height=s->extent.height;
    bank.DepthOrArraySize=1;bank.MipLevels=1;bank.Format=DXGI_FORMAT_R32_TYPELESS;bank.SampleDesc.Count=1;bank.Flags=D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    if(auto r=Allocate(*s,s->static_bank,bank);!r)return r;if(auto r=Allocate(*s,s->dynamic_bank,bank);!r)return r;
    HS_RENDERER_SET_DEBUG_NAME(s->static_bank.resource.Get(), L"LocalShadow.StaticBank"); HS_RENDERER_SET_DEBUG_NAME(s->dynamic_bank.resource.Get(), L"LocalShadow.DynamicBank");
    for(auto &f:s->frames)
    {
        if(auto r=Allocate(*s,f.upload,Buffer(upload_bytes),true);!r)return r;
        const std::pair<AllocationResource *,UINT64> buffers[]{{&f.metadata,sizeof(LocalShadowMetadata)},
            {&f.records,UINT64(profile.maximum_lights)*sizeof(GpuLocalShadowRecord)},
            {&f.draws,UINT64(profile.command_capacity)*sizeof(GpuShadowDrawRecord)},
            {&f.indexed,UINT64(profile.command_capacity)*sizeof(IndexedCommand)},
            {&f.mesh,UINT64(profile.command_capacity)*sizeof(MeshCommand)}};
        for(auto [r,bytes]:buffers)if(auto result=Allocate(*s,*r,Buffer(bytes));!result)return result;
        void *mapped{};D3D12_RANGE empty{};auto hr=f.upload.resource->Map(0,&empty,&mapped);
        if(FAILED(hr))return Native("Map local shadow upload",hr);f.mapped=static_cast<std::byte *>(mapped);
    }
    s->stride=device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    s->dsv_stride=device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    s->allocated+=UINT64(profile.frame_slots)*kLocalShadowDescriptorCount*s->stride+2*s->dsv_stride;
    if(s->allocated>profile.byte_budget)return Failure(ErrorCode::InvalidArgument,"Local shadow descriptor backing exceeds byte_budget.");
    D3D12_DESCRIPTOR_HEAP_DESC hd{};hd.Type=D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;hd.NumDescriptors=profile.frame_slots*kLocalShadowDescriptorCount;
    auto hr=device->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&s->srvs));if(FAILED(hr))return Native("Create local shadow SRVs",hr);
    hd.Type=D3D12_DESCRIPTOR_HEAP_TYPE_DSV;hd.NumDescriptors=2;hr=device->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&s->dsvs));
    if(FAILED(hr))return Native("Create local shadow DSVs",hr);
    D3D12_DEPTH_STENCIL_VIEW_DESC dsv{};dsv.Format=DXGI_FORMAT_D32_FLOAT;dsv.ViewDimension=D3D12_DSV_DIMENSION_TEXTURE2D;
    device->CreateDepthStencilView(s->static_bank.resource.Get(),&dsv,s->Dsv(0));device->CreateDepthStencilView(s->dynamic_bank.resource.Get(),&dsv,s->Dsv(1));
    D3D12_SHADER_RESOURCE_VIEW_DESC texture{};texture.Format=DXGI_FORMAT_R32_FLOAT;texture.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D;
    texture.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;texture.Texture2D.MipLevels=1;
    for(UINT slot=0;slot<profile.frame_slots;++slot)
    {
        auto &f=s->frames[slot];RawSrv(*s,f.metadata.resource.Get(),s->Srv(slot,LocalShadowSrvMetadata));RawSrv(*s,f.records.resource.Get(),s->Srv(slot,LocalShadowSrvRecords));
        device->CreateShaderResourceView(s->static_bank.resource.Get(),&texture,s->Srv(slot,LocalShadowSrvStaticBank));
        device->CreateShaderResourceView(s->dynamic_bank.resource.Get(),&texture,s->Srv(slot,LocalShadowSrvDynamicBank));
        StructuredSrv(*s,f.draws.resource.Get(),HS_LOCAL_SHADOW_DRAW_BYTES,s->Srv(slot,LocalShadowSrvDrawRecords));
    }
    candidate.storage_=std::move(s);return Result::Success();
}
Result LocalShadowSystem::Commit(LocalShadowCandidate &&candidate,const CompletionSet &completed)
{
    if(!candidate.storage_||impl_->pending.graph||(impl_->storage&&!impl_->storage->completion.IsSatisfiedBy(completed)))
        return Failure(ErrorCode::InvalidState,"Local shadow replacement requires a prepared candidate and all queue readers completed.");
    if(impl_->next_generation==UINT64_MAX)
        return Failure(ErrorCode::InvalidState,"Local shadow storage generation is exhausted.");
    candidate.storage_->generation=++impl_->next_generation;
    impl_->storage=std::move(candidate.storage_);impl_->stable={};impl_->status={};impl_->status.enabled=true;
    impl_->status.allocated_bytes=AllocatedBytes();return Result::Success();
}

Result LocalShadowSystem::ResetAfterCompletion(const CompletionSet &completed)
{
    if(impl_->pending.graph||(impl_->storage&&!impl_->storage->completion.IsSatisfiedBy(completed)))
        return Failure(ErrorCode::InvalidState,"Local shadow reset requires every Direct/Compute/Copy reader completed.");
    impl_->storage.reset();impl_->stable={};impl_->status={};return Result::Success();
}
} // namespace hs
