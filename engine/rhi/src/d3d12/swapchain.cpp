#include "internal.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace aether::rhi::detail {
namespace {

constexpr UINT kImages = 3;
constexpr std::uint32_t kLongestInterval = 4;  // refreshes that DXGI can keep a picture by itself

// A swapchain takes no sRGB format; its images may be drawn to as if they had one, though.
DXGI_FORMAT image_format(Format f) { return f == Format::bgra8_srgb ? DXGI_FORMAT_B8G8R8A8_UNORM : to_dxgi(f); }

double seconds_since(LONGLONG ticks) {
    LARGE_INTEGER time{}, rate{};
    QueryPerformanceCounter(&time);
    QueryPerformanceFrequency(&rate);
    return static_cast<double>(time.QuadPart - ticks) / static_cast<double>(rate.QuadPart);
}

// What the display that has most of the window does in a second.
double refreshes(Swapchain& s) {
    const HMONITOR on = MonitorFromWindow(static_cast<HWND>(s.desc.native_layer), MONITOR_DEFAULTTONEAREST);
    if (on == s.monitor) return s.hz;
    s.monitor = on;
    MONITORINFOEXW about{};
    about.cbSize = sizeof(about);
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    const bool known = GetMonitorInfoW(on, &about) && EnumDisplaySettingsW(about.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1;  // 0 and 1: its default
    return s.hz = known ? mode.dmDisplayFrequency : 60;
}

// How many refreshes a picture stays with vsync.
std::uint32_t interval(Swapchain& s) {
    if (s.desc.max_fps == 0) return 1;
    return static_cast<std::uint32_t>(std::max(1.0, std::ceil(refreshes(s) / s.desc.max_fps - 0.1)));  // 59 a second is 60
}

// Asks which picture came to the display last, and when. Nobody tells about those before it.
void look(Swapchain& s) {
    DXGI_FRAME_STATISTICS now_shown{};
    if (s.sent.empty() || FAILED(s.chain->GetFrameStatistics(&now_shown)) || now_shown.SyncQPCTime.QuadPart == 0) return;
    while (!s.sent.empty() && s.sent.front().number <= now_shown.PresentCount) {
        Swapchain::Sent& first = s.sent.front();
        if (first.number == now_shown.PresentCount) {
            const auto later = static_cast<double>(static_cast<std::int32_t>(now_shown.SyncRefreshCount - now_shown.PresentRefreshCount)) / refreshes(s);
            first.timing.shown = now() - seconds_since(now_shown.SyncQPCTime.QuadPart) - later - s.created;
        }
        s.done.push_back(first);
        s.sent.pop_front();
    }
    while (s.done.size() > 256) s.done.pop_front();
}

// DXGI changes or frees its images only when nobody holds one, so those that were handed out are taken back. A list that has recorded
// one and comes to submit later is refused.
void let_go(DeviceState& d, Swapchain& s) {
    if (d.wait_reported()) {  // and then for the last present, which is work for the queue as well
        d.queues[0].queue->Signal(s.fence.Get(), ++s.signalled);
        if (SUCCEEDED(s.fence->SetEventOnCompletion(s.signalled, s.event))) WaitForSingleObject(s.event, 1000);
    }
    const std::lock_guard lock(d.submit_mutex);
    for (const auto& one : s.given)
        if (const auto texture = one.lock()) {
            texture->gone = true;
            texture->resource.Reset();
        }
    s.given.clear();
}

}  // namespace

bool is_layer(void* native) { return native != nullptr && IsWindow(static_cast<HWND>(native)); }

Swapchain::~Swapchain() {
    if (ready != nullptr) CloseHandle(ready);
    if (event != nullptr) CloseHandle(event);
}

Result<void> DeviceState::open(Swapchain& s) {
    ComPtr<IDXGIFactory5> factory;
    if (const HRESULT r = adapter->GetParent(IID_PPV_ARGS(&factory)); FAILED(r)) return fail(refused(r, "no DXGI 1.5"));
    BOOL tearing = FALSE;
    s.may_tear = SUCCEEDED(factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))) && tearing;
    s.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (const HRESULT r = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&s.fence)); FAILED(r) || s.event == nullptr) return fail(refused(r, "no fence for a swapchain"));
    s.flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | (s.may_tear ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
    const DXGI_SWAP_CHAIN_DESC1 d{.Width = s.desc.width, .Height = s.desc.height, .Format = image_format(s.desc.format), .Stereo = FALSE, .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
                                  .BufferCount = kImages, .Scaling = DXGI_SCALING_STRETCH, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .AlphaMode = DXGI_ALPHA_MODE_IGNORE, .Flags = static_cast<UINT>(s.flags)};
    const auto window = static_cast<HWND>(s.desc.native_layer);
    ComPtr<IDXGISwapChain1> chain;
    HRESULT r = factory->CreateSwapChainForHwnd(queues[0].queue.Get(), window, &d, nullptr, nullptr, &chain);
    if (SUCCEEDED(r)) r = chain.As(&s.chain);
    if (FAILED(r)) return fail(refused(r, "DXGI makes no swapchain for this window"));
    factory->MakeWindowAssociation(window, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);  // full screen is the window's business
    s.ready = s.chain->GetFrameLatencyWaitableObject();
    s.size = {s.desc.width, s.desc.height};
    s.format = d.Format;
    return configure(s, s.desc, false);
}

Result<void> DeviceState::configure(Swapchain& s, const SwapchainDesc& d, bool) {
    if (d.hdr) return fail(Error{.code = ErrorCode::capability_missing, .message = "HDR in a window is not written for D3D12 yet", .path = "hdr"});
    s.monitor = nullptr;  // its rate may be another now
    const DXGI_FORMAT format = image_format(d.format);
    if (s.size != std::array{d.width, d.height} || s.format != format) {
        let_go(*this, s);
        if (const HRESULT r = s.chain->ResizeBuffers(kImages, d.width, d.height, format, static_cast<UINT>(s.flags)); FAILED(r)) return fail(refused(r, std::format("DXGI makes no images of {}x{}", d.width, d.height)));
        s.size = {d.width, d.height};
        s.format = format;
    }
    HRESULT r = s.chain->SetColorSpace1(d.format == Format::rgba16_float ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    if (SUCCEEDED(r)) r = s.chain->SetMaximumFrameLatency(d.frame_latency);
    if (FAILED(r)) return fail(refused(r, "DXGI does not take the settings of the swapchain"));
    return {};
}

Result<std::shared_ptr<Texture>> DeviceState::next_image(Swapchain& s) {
    const SwapchainDesc& d = s.desc;
    const auto window = static_cast<HWND>(d.native_layer);
    look(s);
    if (d.vsync) {
        if (s.hidden && s.chain->Present(0, DXGI_PRESENT_TEST) != DXGI_STATUS_OCCLUDED) s.hidden = false;
        if (s.hidden || IsIconic(window) || !IsWindowVisible(window)) {
            Sleep(100);
            return nullptr;
        }
        // Pictures that are to stay longer than DXGI can keep them are begun later.
        if (const std::uint32_t stays = interval(s); stays > kLongestInterval)
            if (const double wait = s.acquired + (stays - 0.5) / refreshes(s) - now(); wait > 0) Sleep(static_cast<DWORD>(wait * 1000));
    }
    if (!s.waited) {
        const DWORD longest = std::max(100u, d.max_fps > 0 ? 2000 / d.max_fps : 0);
        if (WaitForSingleObjectEx(s.ready, longest, FALSE) != WAIT_OBJECT_0) return nullptr;
        s.waited = true;  // once for each picture that is presented
    }
    ComPtr<ID3D12Resource> image;
    if (const HRESULT r = s.chain->GetBuffer(s.chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&image)); FAILED(r)) return fail(refused(r, "DXGI gives no image"));
    auto texture = wrap(std::move(image), {.format = d.format, .width = d.width, .height = d.height, .usage = TextureUsage::attachment, .label = "back buffer"});
    std::erase_if(s.given, [](const auto& one) { return one.expired(); });
    s.given.push_back(texture);
    return texture;
}

Result<void> DeviceState::show(Swapchain& s) {
    std::uint64_t last = 0;  // the submission that the picture waits for, or a later one
    {
        const std::lock_guard lock(submit_mutex);
        last = queues[0].submitted;
    }
    const HRESULT r = s.desc.vsync ? s.chain->Present(std::min(interval(s), kLongestInterval), 0) : s.chain->Present(0, s.may_tear ? DXGI_PRESENT_ALLOW_TEARING : 0);
    if (FAILED(r)) return fail(refused(r, "DXGI does not show the picture"));
    s.waited = false;
    s.hidden = r == DXGI_STATUS_OCCLUDED;
    Swapchain::Sent sent{.submission = last, .timing = {.frame = s.frames, .acquired = s.acquired - s.created}};
    (s.hidden || FAILED(s.chain->GetLastPresentCount(&sent.number)) ? s.done : s.sent).push_back(sent);
    look(s);
    return {};
}

std::vector<PresentTiming> DeviceState::take_timings(Swapchain& s) {
    look(s);
    std::vector<PresentTiming> out;
    const std::lock_guard lock(feedback->mutex);
    for (Swapchain::Sent& one : s.done) {
        if (const auto it = feedback->ends[0].find(one.submission); it != feedback->ends[0].end()) one.timing.finished = it->second - s.created;
        out.push_back(one.timing);
    }
    s.done.clear();
    std::ranges::sort(out, {}, &PresentTiming::frame);
    return out;
}

void DeviceState::close(Swapchain& s) {
    let_go(*this, s);
    s.chain.Reset();
}

}  // namespace aether::rhi::detail
