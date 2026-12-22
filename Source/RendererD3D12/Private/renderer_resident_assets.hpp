#pragma once

#include "d3d12_resources.hpp"

#include <cstdint>
#include <memory>
#include <vector>

namespace hs
{
struct ResidentUtilitySubmission
{
    std::vector<AllocationResource> uploads;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    std::uint64_t fence_value{};
    bool signaled{};
};

}
