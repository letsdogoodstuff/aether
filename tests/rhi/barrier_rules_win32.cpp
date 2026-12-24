// Which global barriers D3D12 refuses, together with the whole list that has them. Measured on Agility SDK 1.621.0, driver 565.90,
// not documented: Microsoft's specification of enhanced barriers does not have these rules. engine/rhi/src/d3d12/commands.cpp keeps to
// them. When a check here fails after a change of the SDK, a rule is gone or another.
#pragma clang diagnostic ignored "-Wlanguage-extension-token"  // __uuidof, which IID_PPV_ARGS is made of

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <d3d12.h>
#include <wrl/client.h>

#include "gpu.h"

using namespace test;
using Microsoft::WRL::ComPtr;

// Not with the debug layer, which reports each of them.
TEST_CASE("which barriers D3D12 refuses" * doctest::skip()) {
    const Texture any = texture({.format = rhi::Format::rgba8_unorm, .width = 4, .height = 4, .label = "of the device"});
    ComPtr<ID3D12Device4> d;
    REQUIRE(SUCCEEDED(static_cast<ID3D12Resource*>(ok(device().native_texture(any)))->GetDevice(IID_PPV_ARGS(&d))));
    struct Side {
        D3D12_BARRIER_SYNC sync;
        D3D12_BARRIER_ACCESS access;
    };
    D3D12_COMMAND_LIST_TYPE type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    const auto taken = [&](const Side& before, const Side& after) {
        ComPtr<ID3D12CommandAllocator> memory;
        ComPtr<ID3D12GraphicsCommandList7> list;
        REQUIRE(SUCCEEDED(d->CreateCommandAllocator(type, IID_PPV_ARGS(&memory))));
        REQUIRE(SUCCEEDED(d->CreateCommandList1(0, type, D3D12_COMMAND_LIST_FLAG_NONE, IID_PPV_ARGS(&list))));
        REQUIRE(SUCCEEDED(list->Reset(memory.Get(), nullptr)));
        const D3D12_GLOBAL_BARRIER barrier{.SyncBefore = before.sync, .SyncAfter = after.sync, .AccessBefore = before.access, .AccessAfter = after.access};
        D3D12_BARRIER_GROUP group{};
        group.Type = D3D12_BARRIER_TYPE_GLOBAL;
        group.NumBarriers = 1;
        group.pGlobalBarriers = &barrier;
        list->Barrier(1, &group);
        if (SUCCEEDED(list->Close())) return true;
        CHECK(FAILED(list->Reset(memory.Get(), nullptr)));  // such a list is lost for good
        return false;
    };
    constexpr D3D12_BARRIER_SYNC all = D3D12_BARRIER_SYNC_ALL, compute = D3D12_BARRIER_SYNC_COMPUTE_SHADING, copies = D3D12_BARRIER_SYNC_COPY;
    constexpr D3D12_BARRIER_ACCESS common = D3D12_BARRIER_ACCESS_COMMON, storage = D3D12_BARRIER_ACCESS_UNORDERED_ACCESS, copied = D3D12_BARRIER_ACCESS_COPY_DEST;

    SUBCASE("from COMMON, but to COMMON") {
        CHECK_FALSE(taken({all, common}, {all, storage}));
        CHECK_FALSE(taken({copies, common}, {copies, D3D12_BARRIER_ACCESS_COPY_SOURCE}));
        CHECK(taken({all, common}, {all, common}));
        CHECK(taken({all, storage}, {all, common}));
    }
    SUBCASE("a stage without an access of its own") {
        CHECK_FALSE(taken({compute | copies, storage}, {compute, storage}));
        CHECK_FALSE(taken({compute | D3D12_BARRIER_SYNC_RENDER_TARGET, storage}, {compute, storage}));
        CHECK(taken({compute | copies, storage | copied}, {compute, storage}));
        CHECK(taken({compute, storage}, {compute, storage | copied}));  // the other way round is no mistake
    }
    SUBCASE("from a depth write, but to depth") {
        CHECK_FALSE(taken({all, D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE}, {all, D3D12_BARRIER_ACCESS_SHADER_RESOURCE}));
        CHECK_FALSE(taken({all, D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE}, {all, common}));
        CHECK(taken({all, D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE}, {all, D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ}));
        CHECK(taken({all, D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ}, {all, D3D12_BARRIER_ACCESS_SHADER_RESOURCE}));
    }
    SUBCASE("an access of the graphics stages in a compute list") {
        CHECK(taken({all, D3D12_BARRIER_ACCESS_RENDER_TARGET}, {all, storage}));
        type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
        CHECK_FALSE(taken({all, D3D12_BARRIER_ACCESS_RENDER_TARGET}, {all, storage}));
        CHECK_FALSE(taken({all, storage}, {all, storage | D3D12_BARRIER_ACCESS_VERTEX_BUFFER}));
        CHECK(taken({all, storage}, {all, storage}));
    }
}

// Which formats a shader may read where it may also write. Feature level 12_0 promises those marked `always`, and the engine's shaders
// read no others that way (https://learn.microsoft.com/en-us/windows/win32/direct3d12/typed-unordered-access-view-loads).
TEST_CASE("storage formats") {
    const Texture any = texture({.format = rhi::Format::rgba8_unorm, .width = 4, .height = 4, .label = "of the device"});
    ComPtr<ID3D12Device4> d;
    REQUIRE(SUCCEEDED(static_cast<ID3D12Resource*>(ok(device().native_texture(any)))->GetDevice(IID_PPV_ARGS(&d))));
    struct One {
        std::string_view name;
        DXGI_FORMAT format;
        bool always;
    };
    for (const One& one : {One{"r32_float", DXGI_FORMAT_R32_FLOAT, true}, One{"r32_uint", DXGI_FORMAT_R32_UINT, true}, One{"rgba32_float", DXGI_FORMAT_R32G32B32A32_FLOAT, true}, One{"rgba32_uint", DXGI_FORMAT_R32G32B32A32_UINT, true},
                           One{"rgba16_float", DXGI_FORMAT_R16G16B16A16_FLOAT, true}, One{"rgba8_unorm", DXGI_FORMAT_R8G8B8A8_UNORM, true}, One{"r16_float", DXGI_FORMAT_R16_FLOAT, true}, One{"r16_uint", DXGI_FORMAT_R16_UINT, true},
                           One{"r8_unorm", DXGI_FORMAT_R8_UNORM, true}, One{"r8_uint", DXGI_FORMAT_R8_UINT, true}, One{"rg32_float", DXGI_FORMAT_R32G32_FLOAT, false}, One{"rg32_uint", DXGI_FORMAT_R32G32_UINT, false},
                           One{"rg16_float", DXGI_FORMAT_R16G16_FLOAT, false}, One{"rg8_unorm", DXGI_FORMAT_R8G8_UNORM, false}, One{"rg11b10_float", DXGI_FORMAT_R11G11B10_FLOAT, false}, One{"rgb10a2_unorm", DXGI_FORMAT_R10G10B10A2_UNORM, false},
                           One{"bgra8_unorm", DXGI_FORMAT_B8G8R8A8_UNORM, false}}) {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT s{.Format = one.format, .Support1 = D3D12_FORMAT_SUPPORT1_NONE, .Support2 = D3D12_FORMAT_SUPPORT2_NONE};
        REQUIRE(SUCCEEDED(d->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &s, sizeof(s))));
        const bool view = (s.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW) != 0, writes = (s.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) != 0, reads = (s.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0;
        MESSAGE(std::string(one.name), ": view ", view, ", written ", writes, ", read ", reads);
        CHECK((!one.always || (view && writes && reads)));
    }
}
