#pragma once

#include <vise/dx12_hook_discovery.hpp>
#include <vise/dx12_overlay_host.hpp>
#include <vise/offline_core.hpp>
#include <vise/vtable_hook.hpp>

#include <array>
#include <atomic>
#include <bitset>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

struct ImGuiContext;
struct ImFont;
struct ImGui_ImplDX12_InitInfo;

namespace vise::core {

// How a re-entered Present / Present1 / ResizeBuffers / ExecuteCommandLists
// detour should behave. depth 0 renders once; a shallow nest (Present calling
// Present1, or an interposer calling back in) passes through; a deep cycle
// returns without calling the original so a proxy swapchain cannot overflow
// the stack.
enum class Dx12PresentEntry {
    outermost,
    nested_passthrough,
    cycle_break,
};

inline constexpr uint32_t kMaxPresentRecursionDepth = 8u;
inline constexpr uint32_t kMaxExecuteListsRecursionDepth = 8u;
inline constexpr uint32_t kMaxResizeRecursionDepth = 8u;

constexpr Dx12PresentEntry classify_dx12_present_entry(uint32_t depth,
                                                       uint32_t max_depth) noexcept
{
    if (depth == 0u)
        return Dx12PresentEntry::outermost;
    if (depth < max_depth)
        return Dx12PresentEntry::nested_passthrough;
    return Dx12PresentEntry::cycle_break;
}

// D3D12 texture dimension limit. Larger client or backbuffer extents show up
// when a minimized or Alt-Tabbed window reports a bogus rect.
inline constexpr uint32_t kOverlayMaxClientExtent = 16384u;

enum class Dx12ClientSizeKind {
    usable,
    minimized,
    bogus,
};

struct Dx12ClientSize {
    Dx12ClientSizeKind kind = Dx12ClientSizeKind::bogus;
    uint32_t width = 0u;
    uint32_t height = 0u;
};

// 0 or negative is a minimized / cloaked client. Anything above the texture
// limit is rejected so a virtual-screen glitch cannot size the overlay.
constexpr Dx12ClientSize classify_overlay_client_size(int64_t width, int64_t height) noexcept
{
    if (width <= 0 || height <= 0)
        return {Dx12ClientSizeKind::minimized, 0u, 0u};
    if (width > static_cast<int64_t>(kOverlayMaxClientExtent) ||
        height > static_cast<int64_t>(kOverlayMaxClientExtent))
        return {Dx12ClientSizeKind::bogus, 0u, 0u};
    return {Dx12ClientSizeKind::usable,
            static_cast<uint32_t>(width),
            static_cast<uint32_t>(height)};
}

constexpr Dx12ClientSize classify_overlay_client_size(double width, double height) noexcept
{
    const bool non_finite = (width != width) || (height != height);
    if (non_finite || width > 1.0e12 || height > 1.0e12 || width < -1.0e12 || height < -1.0e12)
        return {Dx12ClientSizeKind::bogus, 0u, 0u};
    return classify_overlay_client_size(static_cast<int64_t>(width), static_cast<int64_t>(height));
}

struct Dx12OverlayScaleTransform {
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    float font_scale = 1.0f;
    bool scale_draw_data = false;
};

// Maps client-space ImGui layout and input onto the DX12 backbuffer. When the
// window client area and swap-chain backbuffer have different aspect ratios
// (stretched ultrawide or resized windowed mode), vertices and clip rects scale
// independently per axis while text rasterization density stays scalar and
// clamped to [0.25, 4.0].
constexpr Dx12OverlayScaleTransform compute_overlay_scale_transform(
    uint32_t target_w, uint32_t target_h,
    float display_w, float display_h) noexcept
{
    Dx12OverlayScaleTransform out{};
    const bool display_valid =
        display_w > 1.0f && display_h > 1.0f &&
        display_w <= 1.0e12f && display_h <= 1.0e12f;
    if (target_w == 0u || target_h == 0u || !display_valid)
        return out;

    out.scale_x = static_cast<float>(target_w) / display_w;
    out.scale_y = static_cast<float>(target_h) / display_h;
    float font_scale = (out.scale_x < out.scale_y) ? out.scale_x : out.scale_y;
    if (!(font_scale > 0.25f)) {
        font_scale = 0.25f;
    } else if (font_scale > 4.0f) {
        font_scale = 4.0f;
    }
    out.font_scale = font_scale;
    const float dx = (out.scale_x >= 1.0f) ? (out.scale_x - 1.0f) : (1.0f - out.scale_x);
    const float dy = (out.scale_y >= 1.0f) ? (out.scale_y - 1.0f) : (1.0f - out.scale_y);
    out.scale_draw_data = (dx > 0.001f) || (dy > 0.001f);
    return out;
}

// DXGI documents 0 as "keep the current buffer count" (Frame Generation / Streamline
// passes 0 or flips between 2 and 3+). 0 means the count cannot be used.
constexpr uint32_t resolve_swapchain_buffer_count(uint32_t requested,
                                                  uint32_t current,
                                                  uint32_t limit) noexcept
{
    const uint32_t count = (requested == 0u) ? current : requested;
    if (count == 0u || count > limit)
        return 0u;
    return count;
}

constexpr bool is_dxgi_device_lost(HRESULT hr) noexcept
{
    return hr == DXGI_ERROR_DEVICE_REMOVED ||
           hr == DXGI_ERROR_DEVICE_RESET ||
           hr == DXGI_ERROR_DEVICE_HUNG ||
           hr == DXGI_ERROR_DRIVER_INTERNAL_ERROR;
}

// torn_down + same device stays quiet. A different device may initialize again.
enum class Dx12DeviceLossAction {
    none,
    teardown_once,
    stay_down,
    allow_reinit,
};

constexpr Dx12DeviceLossAction classify_dx12_device_loss(HRESULT hr,
                                                         bool torn_down,
                                                         bool same_device) noexcept
{
    if (!torn_down)
        return is_dxgi_device_lost(hr) ? Dx12DeviceLossAction::teardown_once
                                       : Dx12DeviceLossAction::none;
    if (same_device)
        return Dx12DeviceLossAction::stay_down;
    return Dx12DeviceLossAction::allow_reinit;
}

// True when the swap chain's output window was replaced or destroyed.
constexpr bool should_retarget_output_window(bool have_current,
                                             bool current_is_window,
                                             bool same_hwnd) noexcept
{
    if (!have_current || !current_is_window)
        return true;
    return !same_hwnd;
}

// C-ABI-compatible UI draw bridge backed by Dear ImGui.
// Can be passed to plugins (e.g. vise-luau.asi) so they can render custom
// windows, widgets, and screen-space HUD elements without linking ImGui.
struct ViseUiDrawBridge {
    uint32_t size = sizeof(ViseUiDrawBridge);
    void* ctx = nullptr;

    int (VISE_CALL* begin_window)(void* ctx, const char* title,
                                  float x, float y, float w, float h,
                                  uint32_t flags) = nullptr;
    void (VISE_CALL* end_window)(void* ctx) = nullptr;
    void (VISE_CALL* text)(void* ctx, const char* text) = nullptr;
    int (VISE_CALL* button)(void* ctx, const char* label) = nullptr;
    int (VISE_CALL* checkbox)(void* ctx, const char* label, int* in_out_checked) = nullptr;
    int (VISE_CALL* slider_float)(void* ctx, const char* label,
                                  float* in_out_val, float min_v, float max_v) = nullptr;
    int (VISE_CALL* slider_int)(void* ctx, const char* label,
                                int* in_out_val, int min_v, int max_v) = nullptr;
    void (VISE_CALL* separator)(void* ctx) = nullptr;
    void (VISE_CALL* same_line)(void* ctx) = nullptr;
    void (VISE_CALL* push_style_color)(void* ctx, uint32_t target,
                                       float r, float g, float b, float a) = nullptr;
    void (VISE_CALL* pop_style_color)(void* ctx, int count) = nullptr;
    void (VISE_CALL* draw_rect)(void* ctx, float x, float y, float w, float h,
                                float r, float g, float b, float a, float rounding) = nullptr;
    void (VISE_CALL* draw_text)(void* ctx, float x, float y, const char* text,
                                float r, float g, float b, float a) = nullptr;
    void (VISE_CALL* draw_line)(void* ctx, float x1, float y1, float x2, float y2,
                                float r, float g, float b, float a, float thickness) = nullptr;
    int (VISE_CALL* draw_image)(void* ctx, const char* path,
                                float x, float y, float w, float h,
                                float r, float g, float b, float a) = nullptr;
    uint32_t (VISE_CALL* load_font)(void* ctx, const char* path, float size_px) = nullptr;
    int (VISE_CALL* push_font)(void* ctx, uint32_t font_id) = nullptr;
    void (VISE_CALL* pop_font)(void* ctx) = nullptr;
    void (VISE_CALL* measure_text)(void* ctx, const char* text, uint32_t font_id,
                                   float* out_w, float* out_h) = nullptr;
    void (VISE_CALL* draw_text_ex)(void* ctx, float x, float y, const char* text,
                                   float r, float g, float b, float a,
                                   uint32_t font_id) = nullptr;

    // Appended for live streaming RGBA8 canvases and clipped phone/HUD layout.
    // Callers with older bridges must check size >= offsetof(field) + sizeof(field).
    uint32_t (VISE_CALL* create_canvas)(void* ctx, uint32_t width, uint32_t height) = nullptr;
    int (VISE_CALL* update_canvas)(void* ctx, uint32_t canvas_id,
                                   const uint8_t* rgba, std::size_t byte_len,
                                   uint32_t stride_bytes) = nullptr;
    int (VISE_CALL* draw_canvas)(void* ctx, uint32_t canvas_id,
                                 float x, float y, float w, float h,
                                 float r, float g, float b, float a) = nullptr;
    void (VISE_CALL* destroy_canvas)(void* ctx, uint32_t canvas_id) = nullptr;
    void (VISE_CALL* get_viewport_size)(void* ctx, float* out_w, float* out_h) = nullptr;
    void (VISE_CALL* push_clip_rect)(void* ctx, float x, float y, float w, float h) = nullptr;
    void (VISE_CALL* pop_clip_rect)(void* ctx) = nullptr;
    void (VISE_CALL* draw_rect_outline)(void* ctx, float x, float y, float w, float h,
                                        float r, float g, float b, float a,
                                        float rounding, float thickness) = nullptr;

    // One UV rectangle of the static game atlas. The host uploads that picture
    // once; this does not stream the RGBA buffer. Check size before calling.
    int (VISE_CALL* draw_game_atlas)(void* ctx,
                                     float x, float y, float w, float h,
                                     float u0, float v0, float u1, float v1,
                                     float r, float g, float b, float a) = nullptr;
};

// Returns a populated Dear ImGui-backed ViseUiDrawBridge (safe no-op if
// called outside an active ImGui frame or when ImGui is disabled).
ViseUiDrawBridge make_imgui_ui_draw_bridge() noexcept;

// Copies the game atlas into the installed overlay. True when no overlay is
// installed (nothing to keep) or the pixels are stored.
bool store_installed_game_atlas(const uint8_t* rgba, uint32_t width, uint32_t height) noexcept;

struct Dx12OverlayStatus {
    std::string vise_version = "0.1.0";
    std::string matched_build = "unmatched";
    uint64_t tick_count = 0u;
    uint32_t active_plugins = 0u;
    uint32_t verified_natives = 0u;
};

struct Dx12ImGuiStats {
    uint64_t frames_rendered = 0u;
    uint64_t present_calls = 0u;
    uint64_t execute_lists_calls = 0u;
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t buffer_count = 0u;
    uint32_t resize_count = 0u;
    double fps = 0.0;
    bool imgui_initialized = false;
    bool visible = false;
    bool wndproc_hooked = false;
    HRESULT last_hr = S_OK;
};

struct Dx12ScreenshotResult {
    bool ok = false;
    uint32_t width = 0u;
    uint32_t height = 0u;
    std::vector<uint8_t> rgba;
    std::string error;
};

// Self-contained DX12 + Dear ImGui in-game overlay renderer.
//
// Hooks IDXGISwapChain::Present (slot 8), IDXGISwapChain::ResizeBuffers
// (slot 13), and ID3D12CommandQueue::ExecuteCommandLists (slot 10) via COM
// vtable detours, lazily initializes Dear ImGui Win32 + DX12 on the first
// Present once both IDXGISwapChain3* and a matching DIRECT ID3D12CommandQueue*
// are observed, subclasses the swap chain HWND WndProc for VK_INSERT / VK_F2
// toggling and input gating, and handles ResizeBuffers cleanly.
class Dx12ImGuiOverlay {
public:
    static constexpr uint32_t max_buffers = Dx12OverlayHost::max_buffers;
    static constexpr uint32_t frame_ring_size = 8u;
    static_assert(frame_ring_size <= max_buffers, "frame_ring_size must fit within max_buffers");
    static constexpr uint32_t srv_heap_capacity = 1024u;
    static constexpr std::size_t present_vtable_slot = Dx12SwapChainHook::present_vtable_slot;
    static constexpr std::size_t present1_vtable_slot = 22u;
    static constexpr std::size_t resize_buffers_vtable_slot = Dx12SwapChainHook::resize_buffers_vtable_slot;
    static constexpr std::size_t resize_buffers1_vtable_slot = 39u;
    static constexpr std::size_t execute_lists_vtable_slot = Dx12VtableDiscovery::command_queue_execute_lists_slot;

    using RenderCallback = void (*)(void* user);
    using RenderFn = std::function<void()>;
    using KeyFn = std::function<void(uint32_t vk_code, bool down, uint32_t modifiers)>;
    using StatusProvider = std::function<Dx12OverlayStatus()>;

    struct Config {
        bool prefer_warp = false;
        bool enable_insert_toggle = true;
        bool enable_f2_toggle = true;
        bool use_default_window = true;
        // Used when vise.ini is absent. A vise.ini next to the host wins.
        FrameGenCompatMode frame_gen_compat = FrameGenCompatMode::automatic;
        // True when an in-process DX12 overlay consumer (e.g. ViceHook/Kerosene
        // or a native HUD callback) is active so `auto` mode keeps it visible.
        bool in_process_overlay_required = false;
    };

    Dx12ImGuiOverlay() noexcept;
    ~Dx12ImGuiOverlay() noexcept;

    Dx12ImGuiOverlay(const Dx12ImGuiOverlay&) = delete;
    Dx12ImGuiOverlay& operator=(const Dx12ImGuiOverlay&) = delete;
    Dx12ImGuiOverlay(Dx12ImGuiOverlay&&) = delete;
    Dx12ImGuiOverlay& operator=(Dx12ImGuiOverlay&&) = delete;

    // Applies overlay configuration (toggle key behavior, window chrome).
    void set_config(const Config& config) noexcept;
    Config config() const noexcept;

    // Directory that vise.ui.draw_image paths are resolved under. The first
    // root is the flat scripts directory; later roots are runner `packages/`
    // roots that additionally allow `<id>/assets/...` files.
    void set_asset_root(const std::filesystem::path& root);
    void set_asset_roots(const std::vector<std::filesystem::path>& roots);

    // Discovers DX12 COM vtables via probe_dx12_vtables and installs Present,
    // ResizeBuffers, and ExecuteCommandLists hooks process-wide.
    // Returns frame_gen_safe_skip_hr without creating a device when frame
    // generation safe mode refuses the shared dxgi.dll / d3d12.dll vtables.
    HRESULT install(bool prefer_warp = false) noexcept;

    // Applies Config and installs DX12 hooks via automatic vtable discovery.
    HRESULT install_auto_hook(const Config& config) noexcept;
    HRESULT install_auto_hook() noexcept;

    // Installs hooks on the vtables of a specific swap chain (and optional
    // command queue). ImGui still initializes lazily on the first Present.
    // When frame-generation safe mode applies, slots whose vtable lives in
    // dxgi.dll or d3d12.dll are left untouched. A null command queue in that
    // mode does not create a dummy device.
    HRESULT install_for(IDXGISwapChain3* swap_chain,
                        ID3D12CommandQueue* command_queue = nullptr) noexcept;

    // Restores all vtable hooks and WndProc, waits for GPU idle, shuts down
    // Dear ImGui, and releases all DX12 resources. Idempotent.
    void uninstall() noexcept;

    bool installed() const noexcept;
    bool wrapper_detected() const noexcept { return wrapped_.load(std::memory_order_relaxed); }

    void set_visible(bool visible) noexcept;

    // While set, keyboard messages are swallowed before the game sees them (for
    // an overlay that owns input, e.g. a menu drawn by a plugin).
    void set_input_swallow(bool swallow) noexcept;

    // Whether the overlay draws ImGui's software mouse cursor. Defaults to true
    // for the status window; a plugin menu can turn it on only while it is open.
    void set_cursor_visible(bool visible) noexcept;

    // While a plugin menu has a text field focused, printable keys are swallowed
    // as well (the game must not receive what is being typed into the overlay).
    void set_text_input_active(bool active) noexcept;
    void toggle_visible() noexcept;
    bool visible() const noexcept;

    void set_toggle_keys(UINT primary_vk, UINT secondary_vk = VK_F2) noexcept;

    // Optional key that shows/hides the overlay's own status window (plugin menus
    // keep drawing). 0 (the default) means no separate toggle.
    void set_status_toggle_key(UINT vk) noexcept;

    // Whether the overlay's own status window is shown (plugin menus are not
    // affected). Hidden at start if a status toggle key is configured.
    void set_status_visible(bool visible) noexcept;

    void set_status(const Dx12OverlayStatus& status);
    void set_status_provider(StatusProvider provider);

    void set_render_callback(RenderCallback callback, void* user = nullptr) noexcept;
    void set_render_fn(RenderFn fn);
    void set_hud_fn(RenderFn fn);
    void set_key_fn(KeyFn fn, std::function<bool(uint32_t)> blocked = {});
    void set_core(vise::offline::Core* core,
                  vise::offline::Core::UiTabObserver observer = nullptr,
                  void* observer_ctx = nullptr) noexcept;

    Dx12ImGuiStats stats() const noexcept;
    HWND window() const noexcept;

    // Queues a one-shot DX12 backbuffer readback on the next Present and waits up to
    // timeout_ms. Safe to call from any thread (e.g. DevBridge HTTP worker).
    Dx12ScreenshotResult capture_backbuffer(uint32_t timeout_ms = 2000u) noexcept;

    // Loads (once) and draws a texture from a path relative to the asset root.
    bool draw_image_texture(const std::string& relative_path, float x, float y,
                            float w, float h, float r, float g, float b, float a);

    // Loads (once) and draws a texture from an absolute file path.
    // Intended for trusted native compatibility layers (e.g. ViceHook.dll).
    bool draw_image_file(const std::filesystem::path& abs_path, float x, float y,
                         float w, float h, float r, float g, float b, float a);

    // Registers a .ttf/.otf under the asset root. Handle is 1-based. The atlas
    // rebuilds on the render thread before the next NewFrame. 0 means rejected.
    uint32_t load_font(const std::string& relative_path, float size_px,
                       float rasterizer_density = 1.0f);
    int push_font(uint32_t font_id);
    // Rebuilds the font atlas before the next frame (a new text weight was asked for).
    void request_font_rebuild() noexcept;
    void pop_font();
    void measure_text(const char* text, uint32_t font_id, float* out_w, float* out_h);
    void draw_text_ex(float x, float y, const char* text,
                      float r, float g, float b, float a, uint32_t font_id);

    // ImFont* registered under a handle from load_font(), or null until the atlas
    // has been rebuilt. Valid while the overlay's ImGui context is current.
    ImFont* custom_font(uint32_t font_id);

    // Live streaming RGBA8 GPU canvases (safe to create/update/destroy from any
    // thread; draw_canvas runs on the render thread during draw_overlay_ui()).
    uint32_t create_canvas(uint32_t width, uint32_t height);
    bool update_canvas(uint32_t canvas_id, const uint8_t* rgba,
                       std::size_t byte_len, uint32_t stride_bytes = 0u);
    bool draw_canvas(uint32_t canvas_id, float x, float y, float w, float h,
                     float r, float g, float b, float a);
    void destroy_canvas(uint32_t canvas_id);
    // The ViceHook bridge's full-viewport picture: set_compat_layer copies a straight-alpha
    // RGBA8 picture (any thread), draw_compat_layer draws the last one (render thread).
    bool set_compat_layer(const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t stride_bytes);
    bool draw_compat_layer(float x, float y, float w, float h);
    // Keeps one RGBA copy of the game atlas and uploads it once on the render
    // thread. A later call with the same size does not copy again.
    bool upload_game_atlas(const uint8_t* rgba, uint32_t width, uint32_t height);
    bool draw_game_atlas(float x, float y, float w, float h,
                         float u0, float v0, float u1, float v1,
                         float r, float g, float b, float a);
    uint32_t game_atlas_stores() const noexcept;
    void get_viewport_size(float* out_w, float* out_h) const noexcept;
    void push_clip_rect(float x, float y, float w, float h) noexcept;
    void pop_clip_rect() noexcept;
    struct ClipDepth {
        std::size_t stack_depth = 0u;
        int pushed = 0;
    };
    ClipDepth clip_depth() const noexcept { return {clip_push_stack_.size(), clip_push_depth_}; }
    void restore_clip_depth(ClipDepth saved) noexcept;
    void draw_rect_outline(float x, float y, float w, float h,
                           float r, float g, float b, float a,
                           float rounding, float thickness) noexcept;

private:
    struct FrameSlot {
        Microsoft::WRL::ComPtr<ID3D12Resource> render_target;
        D3D12_CPU_DESCRIPTOR_HANDLE rtv_handle{};
    };

    struct CachedTexture {
        Microsoft::WRL::ComPtr<ID3D12Resource> resource;
        Microsoft::WRL::ComPtr<ID3D12Resource> upload;
        UINT64 upload_fence = 0u;
        D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
        D3D12_GPU_DESCRIPTOR_HANDLE gpu{};
        int width = 0;
        int height = 0;
    };

    using PresentFn = HRESULT(WINAPI*)(IDXGISwapChain* swap_chain,
                                       UINT sync_interval,
                                       UINT flags);
    using Present1Fn = HRESULT(WINAPI*)(IDXGISwapChain1* swap_chain,
                                        UINT sync_interval,
                                        UINT present_flags,
                                        const DXGI_PRESENT_PARAMETERS* present_parameters);
    using ResizeBuffersFn = HRESULT(WINAPI*)(IDXGISwapChain* swap_chain,
                                             UINT buffer_count,
                                             UINT width,
                                             UINT height,
                                             DXGI_FORMAT new_format,
                                             UINT swap_chain_flags);
    using ResizeBuffers1Fn = HRESULT(WINAPI*)(IDXGISwapChain3* swap_chain,
                                              UINT buffer_count,
                                              UINT width,
                                              UINT height,
                                              DXGI_FORMAT format,
                                              UINT swap_chain_flags,
                                              const UINT* creation_node_mask,
                                              IUnknown* const* present_queue);
    using ExecuteCommandListsFn = void(WINAPI*)(ID3D12CommandQueue* queue,
                                                UINT num_command_lists,
                                                ID3D12CommandList* const* command_lists);

    static HRESULT WINAPI detour_present(IDXGISwapChain* swap_chain,
                                         UINT sync_interval,
                                         UINT flags);
    static HRESULT WINAPI detour_present1(IDXGISwapChain1* swap_chain,
                                          UINT sync_interval,
                                          UINT present_flags,
                                          const DXGI_PRESENT_PARAMETERS* present_parameters);
    static HRESULT WINAPI detour_resize_buffers(IDXGISwapChain* swap_chain,
                                                UINT buffer_count,
                                                UINT width,
                                                UINT height,
                                                DXGI_FORMAT new_format,
                                                UINT swap_chain_flags);
    static HRESULT WINAPI detour_resize_buffers1(IDXGISwapChain3* swap_chain,
                                                 UINT buffer_count,
                                                 UINT width,
                                                 UINT height,
                                                 DXGI_FORMAT format,
                                                 UINT swap_chain_flags,
                                                 const UINT* creation_node_mask,
                                                 IUnknown* const* present_queue);
    static void WINAPI detour_execute_command_lists(ID3D12CommandQueue* queue,
                                                    UINT num_command_lists,
                                                    ID3D12CommandList* const* command_lists);
    static LRESULT CALLBACK detour_wndproc(HWND hwnd,
                                           UINT message,
                                           WPARAM wparam,
                                           LPARAM lparam);

    static void alloc_srv_descriptor(ImGui_ImplDX12_InitInfo* info,
                                     D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu,
                                     D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu);
    static void free_srv_descriptor(ImGui_ImplDX12_InitInfo* info,
                                    D3D12_CPU_DESCRIPTOR_HANDLE cpu,
                                    D3D12_GPU_DESCRIPTOR_HANDLE gpu);

    void on_execute_command_lists(ID3D12CommandQueue* queue) noexcept;
    void on_present(IDXGISwapChain* swap_chain) noexcept;
    void on_before_resize() noexcept;
    void on_after_resize_succeeded() noexcept;
    void handle_device_lost(HRESULT hr) noexcept;
    void retarget_output_window(HWND hwnd) noexcept;
    bool accept_backbuffer_extent(uint32_t width, uint32_t height) noexcept;
    LRESULT handle_wndproc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);

    HRESULT initialize_renderer(IDXGISwapChain3* swap_chain,
                                ID3D12CommandQueue* command_queue) noexcept;
    HRESULT create_render_targets(uint32_t new_buffer_count) noexcept;
    HRESULT recreate_render_targets() noexcept;
    HRESULT render_imgui_frame() noexcept;
    void draw_overlay_ui() noexcept;
    HRESULT wait_for_fence_value(UINT64 target_value) noexcept;
    HRESULT wait_for_gpu() noexcept;
    void hook_wndproc(HWND hwnd) noexcept;
    void unhook_wndproc() noexcept;
    void shutdown_renderer() noexcept;

    // Generic external ImGui overlay host (e.g. WinMac native Metal backend).
    // Discovered dynamically via GetProcAddress(GetModuleHandleW(NULL), ...);
    // when active, Dear ImGui renders directly through the host without DX12.
    struct ExtOverlayVert {
        float x;
        float y;
        float u;
        float v;
        uint32_t rgba;
    };
    struct ExtOverlayCmd {
        float clip_x;
        float clip_y;
        float clip_z;
        float clip_w;
        uint64_t texture_id;
        uint32_t elem_count;
        uint32_t idx_offset;
        int32_t vtx_offset;
        uint32_t _pad;
    };
    using ExtTickFn = void(__cdecl*)(void* user, void* hwnd, uint32_t width, uint32_t height);
    using ExtRegisterFn = int(__cdecl*)(ExtTickFn tick, void* user);
    using ExtCreateTexFn = uint64_t(__cdecl*)(uint32_t width, uint32_t height, const uint8_t* rgba);
    using ExtDestroyTexFn = void(__cdecl*)(uint64_t texture_id);
    using ExtSubmitFn = void(__cdecl*)(float vp_w, float vp_h,
                                       const ExtOverlayVert* verts, uint32_t vtx_count,
                                       const uint16_t* indices, uint32_t idx_count,
                                       const ExtOverlayCmd* cmds, uint32_t cmd_count);
    bool try_install_external_host() noexcept;
    static void __cdecl external_tick_trampoline(void* user, void* hwnd,
                                                 uint32_t width, uint32_t height) noexcept;
    void on_external_tick(HWND hwnd, uint32_t width, uint32_t height) noexcept;
    void upload_external_font_atlas_locked() noexcept;
    HRESULT install_slots(IDXGISwapChain3* swap_chain, ID3D12CommandQueue* queue_to_hook,
                          ID3D12CommandQueue* command_queue, const Dx12VtableDiscovery* probe) noexcept;
    void release_pinned_modules() noexcept;
    FrameGenCompatMode effective_frame_gen_mode() const noexcept;
    FrameGenSignals effective_frame_gen_signals() const noexcept;
    HRESULT frame_gen_skip_hr() noexcept;
    bool matches_swap_chain(IDXGISwapChain* swap_chain) const noexcept;
    bool draw_image_resolved(const std::filesystem::path& target, float x, float y,
                             float w, float h, float r, float g, float b, float a);
    void rebuild_custom_fonts();
    void* find_custom_font(uint32_t font_id);
    struct LiveCanvas {
        uint32_t id = 0u;
        uint32_t width = 0u;
        uint32_t height = 0u;
        std::vector<uint8_t> staging;
        bool dirty = true;
        Microsoft::WRL::ComPtr<ID3D12Resource> texture;
        std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, max_buffers> upload_buffers{};
        std::array<uint8_t*, max_buffers> upload_mapped{};
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        D3D12_CPU_DESCRIPTOR_HANDLE srv_cpu{};
        D3D12_GPU_DESCRIPTOR_HANDLE srv_gpu{};
        bool gpu_ready = false;
        bool resource_is_psr = false;
        bool gpu_failed = false;
        bool compat_layer = false;
        bool static_atlas = false;
    };
    struct RetiredCanvas {
        uint32_t width = 0u;
        uint32_t height = 0u;
        std::vector<uint8_t> staging;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        bool needs_flush = false;
        bool resource_is_psr = false;
        Microsoft::WRL::ComPtr<ID3D12Resource> texture;
        std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, max_buffers> upload_buffers{};
        std::array<uint8_t*, max_buffers> upload_mapped{};
        D3D12_CPU_DESCRIPTOR_HANDLE srv_cpu{};
        D3D12_GPU_DESCRIPTOR_HANDLE srv_gpu{};
        UINT64 retire_fence = 0u;
    };
    bool ensure_canvas_gpu_locked(LiveCanvas& canvas) noexcept;
    uint32_t next_canvas_id_locked() noexcept;
    void retire_canvas_locked(std::vector<LiveCanvas>::iterator it);
    void flush_live_canvases(uint32_t frame_slot) noexcept;
    void release_canvas_gpu_resources() noexcept;
    void process_pending_screenshot() noexcept;
    void abort_pending_screenshot(const char* reason) noexcept;
    void release_screenshot_gpu_resources() noexcept;

    VtableHook present_hook_{};
    VtableHook present1_hook_{};
    VtableHook resize_buffers_hook_{};
    VtableHook resize_buffers1_hook_{};
    VtableHook execute_lists_hook_{};
    HMODULE pinned_swapchain_module_ = nullptr;
    HMODULE pinned_queue_module_ = nullptr;

    IDXGISwapChain3* target_swap_chain_ = nullptr;
    ID3D12CommandQueue* target_command_queue_ = nullptr;
    // Keep instance-owned vtables alive through CAS restoration.
    Microsoft::WRL::ComPtr<IDXGISwapChain3> hook_chain_;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> hook_queue_;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> observed_queue_;
    std::atomic<bool> wrapped_{false};

    Microsoft::WRL::ComPtr<IDXGISwapChain3> swap_chain_;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> command_queue_;
    Microsoft::WRL::ComPtr<ID3D12Device> device_;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> rtv_heap_;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> srv_heap_;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> command_list_;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
    HANDLE fence_event_ = nullptr;
    std::atomic<UINT64> next_fence_value_{0u};
    UINT rtv_descriptor_size_ = 0u;
    UINT srv_descriptor_size_ = 0u;
    std::bitset<srv_heap_capacity> srv_used_mask_{};
    DXGI_FORMAT rtv_format_ = DXGI_FORMAT_UNKNOWN;
    std::array<FrameSlot, max_buffers> buffers_{};
    std::array<Microsoft::WRL::ComPtr<ID3D12CommandAllocator>, frame_ring_size> frame_allocators_{};
    std::array<UINT64, frame_ring_size> imgui_frame_fences_{};
    uint32_t buffer_count_ = 0u;
    uint32_t imgui_frames_in_flight_ = 0u;
    uint64_t imgui_render_index_ = 0u;
    bool buffers_need_recreate_ = false;

    ImGuiContext* imgui_ctx_ = nullptr;
    bool imgui_win32_init_ = false;
    bool imgui_dx12_init_ = false;

    HWND hwnd_ = nullptr;
    WNDPROC original_wndproc_ = nullptr;
    std::atomic<bool> wndproc_hooked_{false};

    CRITICAL_SECTION imgui_lock_{};
    mutable std::mutex config_mutex_{};
    Dx12OverlayStatus status_{};
    StatusProvider status_provider_{};
    RenderCallback render_callback_ = nullptr;
    void* render_callback_user_ = nullptr;
    RenderFn render_fn_{};
    RenderFn hud_fn_{};
    KeyFn key_fn_{};
    std::function<bool(uint32_t)> key_blocked_{};
    std::atomic<bool> has_hud_fn_{false};
    std::atomic<bool> has_key_fn_{false};
    std::atomic<bool> use_default_window_{true};
    std::atomic<bool> prefer_warp_cfg_{false};
    std::atomic<std::uint8_t> frame_gen_mode_cfg_{
        static_cast<std::uint8_t>(FrameGenCompatMode::automatic)};
    std::atomic<bool> in_process_overlay_required_{false};
    vise::offline::Core* core_ = nullptr;
    vise::offline::Core::UiTabObserver core_observer_ = nullptr;
    void* core_observer_ctx_ = nullptr;

    std::unordered_map<std::string, CachedTexture> images_{};
    std::vector<std::filesystem::path> asset_roots_{};

    struct FontEntry {
        uint32_t handle = 0;
        std::string canonical_utf8;
        float size_px = 0.0f;
        float rasterizer_density = 1.0f;
        void* font_ptr = nullptr;
        bool loaded = false;
        bool failed = false;
    };
    static constexpr std::size_t max_custom_fonts = 32u;
    mutable std::mutex font_mutex_{};
    std::vector<FontEntry> fonts_{};
    bool fonts_dirty_ = false;
    bool keep_font_srv_slot_ = false;
    bool imgui_in_frame_ = false;
    float ui_scale_ = 1.0f;
    float font_ui_scale_ = 1.0f;
    int font_push_depth_ = 0;
    int clip_push_depth_ = 0;
    std::vector<uint8_t> clip_push_stack_{};

    mutable std::mutex canvas_mutex_{};
    uint32_t next_canvas_id_ = 1u;
    std::vector<LiveCanvas> canvases_{};
    std::vector<RetiredCanvas> retired_canvases_{};
    std::mutex compat_layer_mutex_{};       // one picture handed over at a time
    std::vector<uint8_t> compat_layer_spare_{};
    std::atomic<uint32_t> compat_layer_id_{0u};
    std::atomic<uint32_t> game_atlas_stores_{0u};

    std::atomic<bool> device_lost_{false};
    std::atomic<bool> device_lost_noted_{false};
    Microsoft::WRL::ComPtr<ID3D12Device> lost_device_{};
    std::atomic<bool> extent_rejected_noted_{false};

    std::atomic<bool> installed_{false};
    std::atomic<bool> renderer_ready_{false};
    std::atomic<bool> visible_{false};
    std::atomic<bool> swallow_keys_{false};
    std::atomic<bool> text_input_active_{false};
    std::atomic<bool> cursor_visible_{false};
    std::atomic<UINT> status_toggle_vk_{0u};
    std::atomic<bool> status_visible_{true};
    std::atomic<UINT> primary_toggle_vk_{VK_INSERT};
    std::atomic<UINT> secondary_toggle_vk_{VK_F2};

    std::atomic<uint64_t> frames_rendered_{0u};
    std::atomic<uint64_t> present_calls_{0u};
    std::atomic<uint64_t> execute_lists_calls_{0u};
    std::atomic<uint32_t> width_{0u};
    std::atomic<uint32_t> height_{0u};
    std::atomic<float> display_width_{0.0f};
    std::atomic<float> display_height_{0.0f};
    std::atomic<uint32_t> reported_buffer_count_{0u};
    std::atomic<uint32_t> resize_count_{0u};
    std::atomic<HRESULT> last_hr_{S_OK};
    std::atomic<uint32_t> fps_x100_{0u};
    ULONGLONG fps_window_start_ms_ = 0u;
    uint64_t fps_window_frames_ = 0u;

    struct PendingScreenshot {
        bool requested = false;
        bool completed = false;
        Dx12ScreenshotResult result{};
    };
    std::mutex screenshot_call_mutex_{};
    std::mutex screenshot_mutex_{};
    std::condition_variable screenshot_cv_{};
    PendingScreenshot pending_screenshot_{};
    bool screenshot_shutting_down_ = false;
    std::atomic<bool> screenshot_pending_{false};
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> screenshot_allocator_;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> screenshot_cmd_list_;
    Microsoft::WRL::ComPtr<ID3D12Fence> screenshot_fence_;
    HANDLE screenshot_fence_event_ = nullptr;
    UINT64 screenshot_fence_value_ = 0u;

    // External ImGui overlay host state (used when running under WinMac Metal).
    std::atomic<bool> external_host_{false};
    ExtRegisterFn ext_register_ = nullptr;
    ExtCreateTexFn ext_create_tex_ = nullptr;
    ExtDestroyTexFn ext_destroy_tex_ = nullptr;
    ExtSubmitFn ext_submit_ = nullptr;
    uint64_t ext_font_tex_ = 0u;
    std::vector<ExtOverlayVert> ext_verts_{};
    std::vector<uint16_t> ext_indices_{};
    std::vector<ExtOverlayCmd> ext_cmds_{};
};

// Builds a public ABI 1.4 2D overlay drawing vtable backed by the active DX12 ImGui overlay.
vise_draw_api_v1 make_public_overlay_draw_api(const Dx12ImGuiOverlay* overlay) noexcept;

} // namespace vise::core

#endif // _WIN32
