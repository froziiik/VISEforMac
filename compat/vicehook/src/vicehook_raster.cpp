#include "vicehook_raster.hpp"

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <dwrite_3.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <utility>

namespace vise::compat {

using Microsoft::WRL::ComPtr;
using Kind = CompatOverlayState::CommandKind;

namespace {

// ViceHook's drawTextFont fonts (Windows system fonts; DirectWrite falls back if one is missing).
struct FontStyle {
    const wchar_t* family;
    DWRITE_FONT_WEIGHT weight;
    DWRITE_FONT_STRETCH stretch;
};
constexpr FontStyle kFonts[] = {
    {L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STRETCH_NORMAL},              // 0 default
    {L"Impact", DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL},                   // 1 heavy display
    {L"Bahnschrift", DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STRETCH_CONDENSED},             // 2 bold condensed
    {L"Bahnschrift", DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STRETCH_SEMI_CONDENSED},   // 3 text condensed
    {L"Bahnschrift", DWRITE_FONT_WEIGHT_LIGHT, DWRITE_FONT_STRETCH_NORMAL},               // 4 light
    {L"Georgia", DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL},                  // 5 serif
};
static_assert(std::size(kFonts) == CompatOverlayState::max_font + 1);

constexpr uint32_t kMaxPictureDim = 16384u;
constexpr UINT kMaxTextureDim = 8192u;

std::wstring widen(const std::string& utf8)
{
    if (utf8.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0)
        return {};
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}

D2D1_COLOR_F colour(uint32_t rgba)
{
    return D2D1::ColorF(static_cast<float>((rgba >> 24u) & 0xFFu) / 255.0f,
                        static_cast<float>((rgba >> 16u) & 0xFFu) / 255.0f,
                        static_cast<float>((rgba >> 8u) & 0xFFu) / 255.0f,
                        static_cast<float>(rgba & 0xFFu) / 255.0f);
}

// Decoded texture, premultiplied BGRA, with the box around its non-black pixels.
struct Pixels {
    std::vector<uint32_t> px;
    int w = 0;
    int h = 0;
    int x0 = 0;
    int y0 = 0;
    int x1 = -1;
    int y1 = -1;
};

void fill_bbox(Pixels& p)
{
    p.x0 = p.w;
    p.y0 = p.h;
    p.x1 = -1;
    p.y1 = -1;
    for (int y = 0; y < p.h; ++y) {
        for (int x = 0; x < p.w; ++x) {
            if (p.px[static_cast<std::size_t>(y) * static_cast<std::size_t>(p.w) + static_cast<std::size_t>(x)] &
                0x00FCFCFCu) {
                p.x0 = std::min(p.x0, x);
                p.x1 = std::max(p.x1, x);
                p.y0 = std::min(p.y0, y);
                p.y1 = std::max(p.y1, y);
            }
        }
    }
}

std::shared_ptr<Pixels> decode(IWICImagingFactory* wic, const std::string& utf8_path)
{
    if (!wic || utf8_path.empty())
        return nullptr;
    const std::wstring path = widen(utf8_path);
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    UINT w = 0;
    UINT h = 0;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                              WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(wic->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                     nullptr, 0.0, WICBitmapPaletteTypeMedianCut)) ||
        FAILED(converter->GetSize(&w, &h)) || !w || !h || w > kMaxTextureDim || h > kMaxTextureDim) {
        return nullptr;
    }
    auto p = std::make_shared<Pixels>();
    p->w = static_cast<int>(w);
    p->h = static_cast<int>(h);
    try {
        p->px.resize(static_cast<std::size_t>(w) * h);
    } catch (...) {
        return nullptr;
    }
    if (FAILED(converter->CopyPixels(nullptr, w * 4u, w * h * 4u, reinterpret_cast<BYTE*>(p->px.data()))))
        return nullptr;
    fill_bbox(*p);
    return p;
}

// Adds a picture, stretched over (fx, fy, fw, fh) of the W x H premultiplied BGRA target
// with bilinear sampling, its colour multiplied by tint's rgb and by its low byte / 128.
// Light on light: what is under it shows through, brighter.
void add_image(uint8_t* dst_bytes, uint32_t stride, int W, int H, const Pixels& p,
               float fx, float fy, float fw, float fh, uint32_t tint)
{
    const float k = static_cast<float>(tint & 0xFFu) / 128.0f;
    const int mr = static_cast<int>(static_cast<float>((tint >> 24u) & 0xFFu) * k + 0.5f);
    const int mg = static_cast<int>(static_cast<float>((tint >> 16u) & 0xFFu) * k + 0.5f);
    const int mb = static_cast<int>(static_cast<float>((tint >> 8u) & 0xFFu) * k + 0.5f);
    if ((!mr && !mg && !mb) || p.x1 < p.x0)
        return;
    const float X0 = fx * static_cast<float>(W);
    const float Y0 = fy * static_cast<float>(H);
    const float DW = fw * static_cast<float>(W);
    const float DH = fh * static_cast<float>(H);
    // Bound the float-to-integer conversions even for extreme plugin coordinates.
    if (DW < 1.0f || DH < 1.0f || DW > 1.0e8f || DH > 1.0e8f ||
        !(X0 < static_cast<float>(W) && Y0 < static_cast<float>(H) && X0 + DW > 0 && Y0 + DH > 0))
        return;
    const float pw = static_cast<float>(p.w);
    const float ph = static_cast<float>(p.h);
    const int dx0 = std::max(0, static_cast<int>(std::floor(X0 + (static_cast<float>(p.x0) - 1.0f) * DW / pw)));
    const int dx1 = std::min(W, static_cast<int>(std::ceil(X0 + (static_cast<float>(p.x1) + 2.0f) * DW / pw)));
    const int dy0 = std::max(0, static_cast<int>(std::floor(Y0 + (static_cast<float>(p.y0) - 1.0f) * DH / ph)));
    const int dy1 = std::min(H, static_cast<int>(std::ceil(Y0 + (static_cast<float>(p.y1) + 2.0f) * DH / ph)));
    if (dx0 >= dx1 || dy0 >= dy1)
        return;
    std::vector<int> ci(static_cast<std::size_t>(dx1 - dx0));
    std::vector<int> cf(static_cast<std::size_t>(dx1 - dx0));
    for (int x = dx0; x < dx1; ++x) {
        const float u = (static_cast<float>(x) + 0.5f - X0) / DW * pw - 0.5f;
        int i = static_cast<int>(std::floor(u));
        int f = static_cast<int>((u - static_cast<float>(i)) * 256.0f);
        if (i < 0) {
            i = 0;
            f = 0;
        }
        if (i > p.w - 2) {
            i = std::max(0, p.w - 2);
            f = 256;
        }
        ci[static_cast<std::size_t>(x - dx0)] = i;
        cf[static_cast<std::size_t>(x - dx0)] = f;
    }
    const int scale[3] = {mb, mg, mr};
    auto rows = [&](int ya, int yb) {
        for (int y = ya; y < yb; ++y) {
            const float v = (static_cast<float>(y) + 0.5f - Y0) / DH * ph - 0.5f;
            int j = static_cast<int>(std::floor(v));
            int g = static_cast<int>((v - static_cast<float>(j)) * 256.0f);
            if (j < 0) {
                j = 0;
                g = 0;
            }
            if (j > p.h - 2) {
                j = std::max(0, p.h - 2);
                g = 256;
            }
            const uint32_t* r0 = &p.px[static_cast<std::size_t>(j) * static_cast<std::size_t>(p.w)];
            const uint32_t* r1 = p.h == 1 ? r0 : r0 + p.w;
            auto* d = reinterpret_cast<uint32_t*>(dst_bytes + static_cast<std::size_t>(y) * stride);
            for (int x = dx0; x < dx1; ++x) {
                const int i = ci[static_cast<std::size_t>(x - dx0)];
                const int f = cf[static_cast<std::size_t>(x - dx0)];
                const uint32_t a = r0[i];
                const int right = p.w == 1 ? i : i + 1;
                const uint32_t b = r0[right];
                const uint32_t c = r1[i];
                const uint32_t e = r1[right];
                if (!((a | b | c | e) & 0x00FFFFFFu))
                    continue;
                const uint32_t o = d[x];
                int out[3];
                int top = 0;
                for (int ch = 0; ch < 3; ++ch) {
                    const int s = ch * 8;
                    const int t0 = static_cast<int>((a >> s) & 255u) * (256 - f) + static_cast<int>((b >> s) & 255u) * f;
                    const int t1 = static_cast<int>((c >> s) & 255u) * (256 - f) + static_cast<int>((e >> s) & 255u) * f;
                    const int val = ((t0 * (256 - g) + t1 * g) >> 16) * scale[ch] / 255;
                    out[ch] = std::min(255, static_cast<int>((o >> s) & 255u) + val);
                    top = std::max(top, out[ch]);
                }
                const int al = std::max(static_cast<int>(o >> 24u), top);
                d[x] = static_cast<uint32_t>(out[0]) | static_cast<uint32_t>(out[1]) << 8u |
                       static_cast<uint32_t>(out[2]) << 16u | static_cast<uint32_t>(al) << 24u;
            }
        }
    };
    const int n = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) - 1, 1, 8);
    const int span = dy1 - dy0;
    if (n == 1 || span < 64) {
        rows(dy0, dy1);
        return;
    }
    std::vector<std::thread> pool;
    try {
        for (int t = 1; t < n; ++t)
            pool.emplace_back(rows, dy0 + span * t / n, dy0 + span * (t + 1) / n);
    } catch (...) {
        for (auto& th : pool)
            th.join();
        rows(dy0, dy0 + span / n);
        rows(dy0 + span * (static_cast<int>(pool.size()) + 1) / n, dy1);
        return;
    }
    rows(dy0, dy0 + span / n);
    for (auto& th : pool)
        th.join();
}

constexpr uint64_t kGifFrameBudget = 64ull * 1024ull * 1024ull;
constexpr uint64_t kGifFileReadCap = 64ull * 1024ull * 1024ull;
constexpr int kMaxCustomFonts = 64;

struct ComInit {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComInit() = default;
    ~ComInit()
    {
        if (hr == S_OK || hr == S_FALSE)
            CoUninitialize();
    }
    ComInit(const ComInit&) = delete;
    ComInit& operator=(const ComInit&) = delete;
};

ComPtr<IDWriteFactory> shared_dwrite()
{
    static ComPtr<IDWriteFactory> factory;
    static std::once_flag once;
    std::call_once(once, [] {
        ComPtr<IDWriteFactory> created;
        if (SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                          reinterpret_cast<IUnknown**>(created.GetAddressOf())))) {
            factory = created;
        }
    });
    return factory;
}

struct CustomFont {
    int id = 0;
    std::wstring key;
    std::wstring family;
    ComPtr<IDWriteFontCollection> collection;
    DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL;
    DWRITE_FONT_STYLE style = DWRITE_FONT_STYLE_NORMAL;
    DWRITE_FONT_STRETCH stretch = DWRITE_FONT_STRETCH_NORMAL;
};

struct FontRegistry {
    std::mutex mu;
    std::vector<CustomFont> fonts;
    int next_id = 64;
};

FontRegistry& font_registry()
{
    static FontRegistry registry;
    return registry;
}

struct ResolvedFont {
    std::wstring family;
    ComPtr<IDWriteFontCollection> collection;
    DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL;
    DWRITE_FONT_STYLE style = DWRITE_FONT_STYLE_NORMAL;
    DWRITE_FONT_STRETCH stretch = DWRITE_FONT_STRETCH_NORMAL;
    int cache_id = 0;
};

std::wstring family_name(IDWriteFontFace3* face)
{
    ComPtr<IDWriteLocalizedStrings> names;
    if (!face || FAILED(face->GetFamilyNames(&names)) || !names)
        return {};
    UINT32 index = 0;
    BOOL exists = FALSE;
    if (FAILED(names->FindLocaleName(L"en-us", &index, &exists)) || exists == FALSE)
        index = 0;
    UINT32 length = 0;
    if (FAILED(names->GetStringLength(index, &length)) || length == 0 || length > 512u)
        return {};
    std::wstring out(length, L'\0');
    if (FAILED(names->GetString(index, out.data(), length + 1u)))
        return {};
    return out;
}

bool style_matches(DWRITE_FONT_STYLE style, bool italic)
{
    if (italic)
        return style == DWRITE_FONT_STYLE_ITALIC || style == DWRITE_FONT_STYLE_OBLIQUE;
    return style == DWRITE_FONT_STYLE_NORMAL;
}

bool load_file_font(IDWriteFactory* dw, const wchar_t* file_path, int weight, bool italic, CustomFont& out)
{
    ComPtr<IDWriteFactory3> dw3;
    if (!dw ||
        FAILED(dw->QueryInterface(__uuidof(IDWriteFactory3), reinterpret_cast<void**>(dw3.ReleaseAndGetAddressOf()))) ||
        !dw3 || !file_path) {
        return false;
    }
    ComPtr<IDWriteFontFile> file;
    BOOL supported = FALSE;
    DWRITE_FONT_FILE_TYPE file_type = DWRITE_FONT_FILE_TYPE_UNKNOWN;
    DWRITE_FONT_FACE_TYPE face_type = DWRITE_FONT_FACE_TYPE_UNKNOWN;
    UINT32 face_count = 0;
    if (FAILED(dw3->CreateFontFileReference(file_path, nullptr, &file)) || !file ||
        FAILED(file->Analyze(&supported, &file_type, &face_type, &face_count)) || supported == FALSE ||
        face_count == 0 || face_count > 32u) {
        return false;
    }
    ComPtr<IDWriteFontSetBuilder> builder;
    if (FAILED(dw3->CreateFontSetBuilder(&builder)) || !builder)
        return false;

    struct FaceRec {
        DWRITE_FONT_WEIGHT weight;
        DWRITE_FONT_STYLE style;
        DWRITE_FONT_STRETCH stretch;
        std::wstring family;
    };
    std::vector<FaceRec> faces;
    for (UINT32 index = 0; index < face_count; ++index) {
        ComPtr<IDWriteFontFaceReference> ref;
        ComPtr<IDWriteFontFace3> face;
        if (FAILED(dw3->CreateFontFaceReference(file.Get(), index, DWRITE_FONT_SIMULATIONS_NONE, &ref)) || !ref ||
            FAILED(ref->CreateFontFace(&face)) || !face) {
            continue;
        }
        FaceRec rec;
        rec.weight = face->GetWeight();
        rec.style = face->GetStyle();
        rec.stretch = face->GetStretch();
        rec.family = family_name(face.Get());
        if (rec.family.empty() || FAILED(builder->AddFontFaceReference(ref.Get())))
            continue;
        faces.push_back(std::move(rec));
    }
    if (faces.empty())
        return false;
    const FaceRec* best = nullptr;
    int best_dist = 0;
    bool best_style = false;
    for (const FaceRec& face : faces) {
        const bool ok = style_matches(face.style, italic);
        const int dist = weight == 0 ? 0 : std::abs(static_cast<int>(face.weight) - weight);
        if (!best || (ok && !best_style) || (ok == best_style && weight != 0 && dist < best_dist)) {
            best = &face;
            best_dist = dist;
            best_style = ok;
        }
    }
    if (!best)
        return false;
    ComPtr<IDWriteFontSet> set;
    ComPtr<IDWriteFontCollection1> collection;
    if (FAILED(builder->CreateFontSet(&set)) || !set ||
        FAILED(dw3->CreateFontCollectionFromFontSet(set.Get(), &collection)) || !collection) {
        return false;
    }
    out.family = best->family;
    out.collection = collection;
    out.weight = weight == 0 ? best->weight : static_cast<DWRITE_FONT_WEIGHT>(weight);
    out.style = italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL;
    out.stretch = best->stretch;
    return true;
}

bool load_family_font(IDWriteFactory* dw, const std::wstring& family, int weight, bool italic, CustomFont& out)
{
    if (!dw || family.empty())
        return false;
    const int use_weight = weight == 0 ? 400 : weight;
    ComPtr<IDWriteFontCollection> system;
    UINT32 index = 0;
    BOOL exists = FALSE;
    if (FAILED(dw->GetSystemFontCollection(&system, FALSE)) || !system ||
        FAILED(system->FindFamilyName(family.c_str(), &index, &exists)) || exists == FALSE) {
        return false;
    }
    out.family = family;
    out.collection.Reset();
    out.weight = static_cast<DWRITE_FONT_WEIGHT>(use_weight);
    out.style = italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL;
    out.stretch = DWRITE_FONT_STRETCH_NORMAL;
    return true;
}

ResolvedFont resolve_font(int font)
{
    ResolvedFont out;
    if (font >= 64) {
        auto& reg = font_registry();
        std::lock_guard lock(reg.mu);
        for (const CustomFont& custom : reg.fonts) {
            if (custom.id != font || custom.family.empty())
                continue;
            out.family = custom.family;
            out.collection = custom.collection;
            out.weight = custom.weight;
            out.style = custom.style;
            out.stretch = custom.stretch;
            out.cache_id = font;
            return out;
        }
    }
    const int idx = font >= 0 && font <= CompatOverlayState::max_font ? font : 0;
    out.family = kFonts[static_cast<std::size_t>(idx)].family;
    out.weight = kFonts[static_cast<std::size_t>(idx)].weight;
    out.style = DWRITE_FONT_STYLE_NORMAL;
    out.stretch = kFonts[static_cast<std::size_t>(idx)].stretch;
    out.cache_id = idx;
    return out;
}

struct GifSrc {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    int delay_ms = 100;
    int disposal = 0;
};

struct GifParsed {
    bool ok = false;
    int width = 0;
    int height = 0;
    int plays = 1;
    bool can_animate = false;
    std::vector<GifSrc> frames;
};

struct GifAnim {
    int width = 0;
    int height = 0;
    int frames = 1;
    int duration_ms = 0;
    int plays = 1;
    bool animated = false;
    std::vector<std::shared_ptr<Pixels>> canvases;
    std::vector<int> delays;
};

struct GifCache {
    std::mutex mu;
    std::map<std::string, std::shared_ptr<const GifAnim>> map;
};

GifCache& gif_cache()
{
    static GifCache cache;
    return cache;
}

struct GifHit {
    std::shared_ptr<const GifAnim> anim;
    bool found = false;
};

GifHit gif_find(const std::string& path)
{
    GifHit hit;
    if (path.empty())
        return hit;
    auto& cache = gif_cache();
    std::lock_guard lock(cache.mu);
    const auto it = cache.map.find(path);
    if (it == cache.map.end())
        return hit;
    hit.found = true;
    hit.anim = it->second;
    return hit;
}

void gif_erase(const std::string& path)
{
    if (path.empty())
        return;
    auto& cache = gif_cache();
    std::lock_guard lock(cache.mu);
    cache.map.erase(path);
}

bool canvas_fits(int w, int h)
{
    if (w <= 0 || h <= 0 || w > static_cast<int>(kMaxTextureDim) || h > static_cast<int>(kMaxTextureDim))
        return false;
    const uint64_t bytes = static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4ull;
    return bytes > 0 && bytes <= kGifFrameBudget;
}

bool read_subblocks(const uint8_t* data, std::size_t n, std::size_t& i, std::vector<uint8_t>* out)
{
    int guard = 0;
    while (i < n && guard++ < 8192) {
        const uint8_t len = data[i++];
        if (len == 0)
            return true;
        if (i + len > n)
            return false;
        if (out && out->size() < 1024u * 1024u)
            out->insert(out->end(), data + i, data + i + len);
        i += len;
    }
    return false;
}

int read_u16(const uint8_t* p)
{
    return static_cast<int>(p[0] | (static_cast<unsigned>(p[1]) << 8u));
}

GifParsed parse_gif(const std::vector<uint8_t>& file)
{
    GifParsed parsed;
    if (file.size() < 13 ||
        (std::memcmp(file.data(), "GIF87a", 6) != 0 && std::memcmp(file.data(), "GIF89a", 6) != 0)) {
        return parsed;
    }
    const uint8_t* data = file.data();
    const std::size_t n = file.size();
    std::size_t i = 6;
    parsed.width = read_u16(data + i);
    parsed.height = read_u16(data + i + 2);
    const uint8_t packed = data[i + 4];
    i += 7;
    if (parsed.width <= 0 || parsed.height <= 0 || parsed.width > 65535 || parsed.height > 65535)
        return parsed;
    parsed.ok = true;
    if ((packed & 0x80u) != 0) {
        const unsigned gct = 3u * (1u << ((packed & 7u) + 1u));
        if (i + gct > n)
            return parsed;
        i += gct;
    }
    int delay_ms = 100;
    int disposal = 0;
    int blocks = 0;
    while (i < n && blocks++ < 8192 && parsed.frames.size() < 4096u) {
        const uint8_t block = data[i++];
        if (block == 0x3B)
            break;
        if (block == 0x21) {
            if (i >= n)
                break;
            const uint8_t label = data[i++];
            std::vector<uint8_t> payload;
            if (!read_subblocks(data, n, i, &payload))
                break;
            if (label == 0xF9 && payload.size() >= 4u) {
                disposal = (payload[0] >> 2) & 7;
                const int centiseconds = payload[1] | (payload[2] << 8);
                const int ms = centiseconds * 10;
                delay_ms = ms < 20 ? 100 : ms;
            } else if (label == 0xFF && payload.size() >= 14u &&
                       std::memcmp(payload.data(), "NETSCAPE2.0", 11) == 0 && payload[11] == 1) {
                const int loop = payload[12] | (payload[13] << 8);
                parsed.plays = loop == 0 ? -1 : loop + 1;
            }
            continue;
        }
        if (block != 0x2C)
            break;
        if (i + 9 > n)
            break;
        GifSrc frame;
        frame.x = read_u16(data + i);
        frame.y = read_u16(data + i + 2);
        frame.w = read_u16(data + i + 4);
        frame.h = read_u16(data + i + 6);
        const uint8_t image_packed = data[i + 8];
        i += 9;
        if ((image_packed & 0x80u) != 0) {
            const unsigned lct = 3u * (1u << ((image_packed & 7u) + 1u));
            if (i + lct > n)
                break;
            i += lct;
        }
        if (i >= n)
            break;
        ++i;
        if (!read_subblocks(data, n, i, nullptr))
            break;
        frame.delay_ms = delay_ms;
        frame.disposal = disposal;
        if (frame.w > 0 && frame.h > 0)
            parsed.frames.push_back(frame);
        delay_ms = 100;
        disposal = 0;
    }
    parsed.can_animate = parsed.frames.size() >= 2 && canvas_fits(parsed.width, parsed.height);
    return parsed;
}

bool wic_frame_bgra(IWICImagingFactory* wic, IWICBitmapDecoder* decoder, UINT index, std::vector<uint32_t>& px,
                    UINT& w, UINT& h)
{
    px.clear();
    w = 0;
    h = 0;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    if (!wic || !decoder || FAILED(decoder->GetFrame(index, &frame)) || FAILED(wic->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                     WICBitmapPaletteTypeMedianCut)) ||
        FAILED(converter->GetSize(&w, &h)) || w == 0 || h == 0 || w > kMaxTextureDim || h > kMaxTextureDim) {
        return false;
    }
    const uint64_t bytes = static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4ull;
    if (bytes == 0 || bytes > kGifFrameBudget)
        return false;
    try {
        px.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
    } catch (...) {
        return false;
    }
    const UINT stride = w * 4u;
    const UINT size = stride * h;
    return SUCCEEDED(converter->CopyPixels(nullptr, stride, size, reinterpret_cast<BYTE*>(px.data())));
}

bool wic_still_size(IWICImagingFactory* wic, const std::wstring& path, int& w, int& h)
{
    w = 0;
    h = 0;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    UINT uw = 0;
    UINT uh = 0;
    if (!wic ||
        FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                              &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&uw, &uh)) || uw == 0 || uh == 0 || uw > 65535u ||
        uh > 65535u) {
        return false;
    }
    w = static_cast<int>(uw);
    h = static_cast<int>(uh);
    return true;
}

void clear_rect(std::vector<uint32_t>& canvas, int sw, int sh, int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0 || sw <= 0 || sh <= 0)
        return;
    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(sw, x + w);
    const int y1 = std::min(sh, y + h);
    for (int row = y0; row < y1; ++row) {
        uint32_t* dst = canvas.data() + static_cast<std::size_t>(row) * static_cast<std::size_t>(sw);
        for (int col = x0; col < x1; ++col)
            dst[col] = 0u;
    }
}

void blit_opaque(std::vector<uint32_t>& canvas, int sw, int sh, int dx, int dy, const std::vector<uint32_t>& src,
                 int fw, int fh)
{
    if (fw <= 0 || fh <= 0 || sw <= 0 || sh <= 0)
        return;
    const std::size_t need = static_cast<std::size_t>(fw) * static_cast<std::size_t>(fh);
    if (src.size() < need)
        return;
    for (int row = 0; row < fh; ++row) {
        const int cy = dy + row;
        if (cy < 0 || cy >= sh)
            continue;
        const uint32_t* srow = src.data() + static_cast<std::size_t>(row) * static_cast<std::size_t>(fw);
        uint32_t* drow = canvas.data() + static_cast<std::size_t>(cy) * static_cast<std::size_t>(sw);
        for (int col = 0; col < fw; ++col) {
            const int cx = dx + col;
            if (cx < 0 || cx >= sw)
                continue;
            const uint32_t pixel = srow[col];
            if ((pixel >> 24u) == 0u)
                continue;
            drow[cx] = pixel;
        }
    }
}

std::shared_ptr<GifAnim> make_still(int w, int h)
{
    if (w <= 0 || h <= 0 || w > 65535 || h > 65535)
        return nullptr;
    auto anim = std::make_shared<GifAnim>();
    anim->width = w;
    anim->height = h;
    anim->frames = 1;
    anim->duration_ms = 0;
    anim->plays = 1;
    anim->animated = false;
    return anim;
}

std::shared_ptr<GifAnim> compose_gif(IWICImagingFactory* wic, const std::wstring& path, const GifParsed& parsed)
{
    if (!wic || !parsed.can_animate)
        return nullptr;
    ComPtr<IWICBitmapDecoder> decoder;
    UINT wic_count = 0;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                              &decoder)) ||
        !decoder || FAILED(decoder->GetFrameCount(&wic_count)) || wic_count < 2u) {
        return nullptr;
    }
    const int count = std::min(static_cast<int>(parsed.frames.size()), static_cast<int>(wic_count));
    if (count < 2)
        return nullptr;
    const uint64_t canvas_bytes =
        static_cast<uint64_t>(parsed.width) * static_cast<uint64_t>(parsed.height) * 4ull;
    std::vector<uint32_t> canvas(static_cast<std::size_t>(parsed.width) * static_cast<std::size_t>(parsed.height), 0u);
    std::vector<uint32_t> backup;
    auto anim = std::make_shared<GifAnim>();
    uint64_t used = 0;
    int prev_disposal = 0;
    int prev_x = 0;
    int prev_y = 0;
    int prev_w = 0;
    int prev_h = 0;
    for (int i = 0; i < count; ++i) {
        if (used + canvas_bytes > kGifFrameBudget)
            break;
        if (prev_disposal == 2)
            clear_rect(canvas, parsed.width, parsed.height, prev_x, prev_y, prev_w, prev_h);
        else if (prev_disposal == 3 && !backup.empty())
            canvas = backup;
        const GifSrc& src = parsed.frames[static_cast<std::size_t>(i)];
        if (src.disposal == 3)
            backup = canvas;
        std::vector<uint32_t> frame_px;
        UINT fw = 0;
        UINT fh = 0;
        if (!wic_frame_bgra(wic, decoder.Get(), static_cast<UINT>(i), frame_px, fw, fh))
            break;
        blit_opaque(canvas, parsed.width, parsed.height, src.x, src.y, frame_px, static_cast<int>(fw),
                    static_cast<int>(fh));
        auto pic = std::make_shared<Pixels>();
        pic->w = parsed.width;
        pic->h = parsed.height;
        pic->px = canvas;
        fill_bbox(*pic);
        anim->canvases.push_back(std::move(pic));
        anim->delays.push_back(src.delay_ms);
        used += canvas_bytes;
        prev_disposal = src.disposal;
        prev_x = src.x;
        prev_y = src.y;
        prev_w = src.w;
        prev_h = src.h;
    }
    if (anim->canvases.size() < 2)
        return nullptr;
    anim->width = parsed.width;
    anim->height = parsed.height;
    anim->frames = static_cast<int>(anim->canvases.size());
    int duration = 0;
    for (int delay : anim->delays) {
        if (delay < 0)
            delay = 0;
        if (duration > std::numeric_limits<int>::max() - delay) {
            duration = std::numeric_limits<int>::max();
            break;
        }
        duration += delay;
    }
    anim->duration_ms = duration;
    anim->animated = duration > 0;
    anim->plays = parsed.plays;
    if (!anim->animated || anim->frames < 2)
        return nullptr;
    return anim;
}

bool read_capped(const std::wstring& path, std::vector<uint8_t>& file, bool& too_big)
{
    file.clear();
    too_big = false;
    std::ifstream in(path.c_str(), std::ios::binary);
    if (!in)
        return false;
    in.seekg(0, std::ios::end);
    const std::streamoff end = in.tellg();
    if (end < 0)
        return false;
    const auto size = static_cast<uint64_t>(end);
    if (size > kGifFileReadCap) {
        too_big = true;
        return true;
    }
    if (size == 0)
        return true;
    try {
        file.resize(static_cast<std::size_t>(size));
    } catch (...) {
        return false;
    }
    in.seekg(0);
    in.read(reinterpret_cast<char*>(file.data()), static_cast<std::streamsize>(file.size()));
    if (!in) {
        file.clear();
        return false;
    }
    return true;
}

std::shared_ptr<const GifAnim> decode_image_info(const std::string& utf8)
{
    const std::wstring path = widen(utf8);
    if (path.empty())
        return nullptr;
    std::vector<uint8_t> file;
    bool too_big = false;
    (void)read_capped(path, file, too_big);
    const bool is_gif = !too_big && file.size() >= 6 &&
                        (std::memcmp(file.data(), "GIF87a", 6) == 0 || std::memcmp(file.data(), "GIF89a", 6) == 0);
    GifParsed parsed;
    if (is_gif)
        parsed = parse_gif(file);

    ComInit com;
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) || !wic) {
        if (parsed.ok)
            return make_still(parsed.width, parsed.height);
        return nullptr;
    }
    if (parsed.can_animate) {
        if (std::shared_ptr<GifAnim> anim = compose_gif(wic.Get(), path, parsed))
            return anim;
    }
    int w = 0;
    int h = 0;
    if (parsed.ok) {
        w = parsed.width;
        h = parsed.height;
    } else if (!wic_still_size(wic.Get(), path, w, h)) {
        return nullptr;
    }
    return make_still(w, h);
}

std::shared_ptr<const GifAnim> gif_load(const std::string& path)
{
    if (path.empty())
        return nullptr;
    {
        const GifHit hit = gif_find(path);
        if (hit.found)
            return hit.anim;
    }
    std::shared_ptr<const GifAnim> built;
    try {
        built = decode_image_info(path);
    } catch (...) {
        built.reset();
    }
    auto& cache = gif_cache();
    std::lock_guard lock(cache.mu);
    const auto [it, inserted] = cache.map.emplace(path, built);
    if (!inserted)
        return it->second;
    return built;
}

int gif_index_at(const GifAnim& anim, std::chrono::steady_clock::time_point started,
                 std::chrono::steady_clock::time_point now, int& wait_ms)
{
    wait_ms = -1;
    const int count = static_cast<int>(anim.canvases.size());
    if (count <= 1 || anim.duration_ms <= 0)
        return 0;
    const auto elapsed_count = std::chrono::duration_cast<std::chrono::milliseconds>(now - started).count();
    const int64_t elapsed = elapsed_count > 0 ? elapsed_count : 0;
    if (anim.plays >= 0) {
        const int64_t total = static_cast<int64_t>(anim.duration_ms) * static_cast<int64_t>(anim.plays);
        if (elapsed >= total)
            return count - 1;
    }
    const int into = static_cast<int>(elapsed % static_cast<int64_t>(anim.duration_ms));
    int acc = 0;
    for (int i = 0; i < count; ++i) {
        int delay = 100;
        if (i < static_cast<int>(anim.delays.size()))
            delay = anim.delays[static_cast<std::size_t>(i)];
        if (delay < 1)
            delay = 1;
        if (into < acc + delay) {
            const int remain = acc + delay - into;
            wait_ms = std::min(60000, std::max(1, remain));
            return i;
        }
        acc += delay;
    }
    return count - 1;
}

} // namespace

int vicehook_create_font(const wchar_t* file_path, const char* family_utf8, int weight, bool italic) noexcept
{
    if (weight < 0 || weight > 999)
        return -1;
    try {
        const bool from_file = file_path != nullptr && file_path[0] != L'\0';
        std::wstring key;
        std::wstring family;
        int stored_weight = weight;
        if (from_file) {
            std::wstring path(file_path);
            if (path.empty() || path.size() > 32768u)
                return -1;
            CharLowerBuffW(path.data(), static_cast<DWORD>(path.size()));
            key = L"f:";
            key += path;
        } else if (family_utf8 != nullptr && family_utf8[0] != '\0') {
            family = widen(std::string(family_utf8));
            if (family.empty() || family.size() > 512u)
                return -1;
            if (stored_weight == 0)
                stored_weight = 400;
            std::wstring folded = family;
            CharLowerBuffW(folded.data(), static_cast<DWORD>(folded.size()));
            key = L"n:";
            key += folded;
        } else {
            return -1;
        }
        key += L"|";
        key += std::to_wstring(stored_weight);
        key += italic ? L"|1" : L"|0";

        auto& reg = font_registry();
        std::lock_guard lock(reg.mu);
        for (const CustomFont& existing : reg.fonts) {
            if (existing.key == key)
                return existing.id;
        }
        if (static_cast<int>(reg.fonts.size()) >= kMaxCustomFonts)
            return -1;
        ComPtr<IDWriteFactory> dw = shared_dwrite();
        CustomFont created;
        const bool loaded = from_file ? load_file_font(dw.Get(), file_path, weight, italic, created)
                                      : load_family_font(dw.Get(), family, stored_weight, italic, created);
        if (!loaded || created.family.empty())
            return -1;
        created.id = reg.next_id;
        created.key = std::move(key);
        reg.fonts.push_back(std::move(created));
        ++reg.next_id;
        return reg.fonts.back().id;
    } catch (...) {
        return -1;
    }
}

bool vicehook_image_info(const std::string& utf8_path, int& width, int& height, int& frames,
                         int& duration_ms) noexcept
{
    width = 0;
    height = 0;
    frames = 0;
    duration_ms = 0;
    try {
        const std::shared_ptr<const GifAnim> anim = gif_load(utf8_path);
        if (!anim || anim->width <= 0 || anim->height <= 0 || anim->frames <= 0)
            return false;
        width = anim->width;
        height = anim->height;
        frames = anim->frames;
        duration_ms = anim->animated ? anim->duration_ms : 0;
        return true;
    } catch (...) {
        return false;
    }
}

struct ViceHookRaster::Impl {
    struct Texture {
        std::shared_ptr<Pixels> cpu;
        ComPtr<ID2D1Bitmap> bitmap;
        int bitmap_frame = -2;
        bool failed = false;
        bool additive = false; // drawn by drawImageAdd: keep the pixels
    };

    struct GifPlay {
        bool started = false;
        std::chrono::steady_clock::time_point started_at{};
        int shown = 0;
    };

    struct SdfKey {
        std::string path;
        uint32_t sx = 0u, sy = 0u, sw = 0u, sh = 0u;
        uint32_t dw = 0u, dh = 0u;
        uint32_t rgba = 0u;
        uint32_t spread = 0u;
        auto operator<=>(const SdfKey&) const = default;
    };

    static uint32_t float_bits(float v) noexcept
    {
        uint32_t bits = 0u;
        std::memcpy(&bits, &v, sizeof(bits));
        return bits;
    }

    ComPtr<ID2D1Factory> d2d;
    ComPtr<IDWriteFactory> dw;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> picture;
    ComPtr<ID2D1RenderTarget> rt;
    ComPtr<ID2D1SolidColorBrush> brush;
    uint32_t width = 0u;
    uint32_t height = 0u;
    std::map<std::string, Texture> textures;
    std::map<std::string, GifPlay> plays;
    std::map<SdfKey, ComPtr<ID2D1Bitmap>> sdf_cache;
    std::map<std::pair<int32_t, float>, ComPtr<IDWriteTextFormat>> formats;
    std::vector<uint8_t> rgba;
    int anim_wait_ = -1;

    bool init() noexcept
    {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.ReleaseAndGetAddressOf())))
            return false;
        dw = shared_dwrite();
        if (!dw)
            return false;
        // Without WIC there are no images and no picture to paint into.
        return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                          IID_PPV_ARGS(wic.ReleaseAndGetAddressOf())));
    }

    bool resize(uint32_t w, uint32_t h) noexcept
    {
        if (rt && w == width && h == height)
            return true;
        rt.Reset();
        brush.Reset();
        picture.Reset();
        for (auto& [path, tex] : textures) {
            // Bitmaps belong to the old target: keep the pixels so they can be made again.
            if (tex.bitmap && !tex.cpu)
                tex.failed = false;
            tex.bitmap.Reset();
            tex.bitmap_frame = -2;
        }
        sdf_cache.clear();
        width = height = 0u;
        if (FAILED(wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &picture)))
            return false;
        // Software, 96 dpi: one unit is one pixel, rasterised on the CPU like ViceHook's own overlay.
        const auto props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        if (FAILED(d2d->CreateWicBitmapRenderTarget(picture.Get(), props, &rt)))
            return false;
        rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        if (FAILED(rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), &brush))) {
            rt.Reset();
            return false;
        }
        width = w;
        height = h;
        return true;
    }

    Texture& texture_entry(const std::string& path) { return textures[path]; }

    void note_wait(int wait)
    {
        if (wait > 0 && (anim_wait_ < 0 || wait < anim_wait_))
            anim_wait_ = wait;
    }

    // -1: not an animated GIF (use the still decoder). >= 0: canvas index.
    int take_frame(const Command& cmd, std::chrono::steady_clock::time_point now)
    {
        if (cmd.text.empty())
            return -1;
        const std::shared_ptr<const GifAnim> anim = gif_load(cmd.text);
        if (!anim || !anim->animated || anim->canvases.empty())
            return -1;
        const int count = static_cast<int>(anim->canvases.size());
        if (count <= 0)
            return -1;
        if (cmd.image_frame >= 0)
            return static_cast<int>(static_cast<unsigned>(cmd.image_frame) % static_cast<unsigned>(count));
        GifPlay& play = plays[cmd.text];
        if (!play.started) {
            play.started = true;
            play.started_at = now;
        }
        int wait = -1;
        const int index = gif_index_at(*anim, play.started_at, now, wait);
        play.shown = index;
        note_wait(wait);
        return index;
    }

    bool animation_moved(const std::vector<Command>& commands, std::chrono::steady_clock::time_point now,
                         int& wait_ms) const
    {
        wait_ms = -1;
        bool moved = false;
        for (const Command& cmd : commands) {
            if ((cmd.kind != Kind::image && cmd.kind != Kind::image_additive) || cmd.text.empty() ||
                cmd.image_frame >= 0) {
                continue;
            }
            const GifHit hit = gif_find(cmd.text);
            if (!hit.found) {
                moved = true;
                continue;
            }
            if (!hit.anim || !hit.anim->animated || hit.anim->canvases.empty())
                continue;
            const auto play = plays.find(cmd.text);
            if (play == plays.end() || !play->second.started) {
                moved = true;
                continue;
            }
            int wait = -1;
            const int index = gif_index_at(*hit.anim, play->second.started_at, now, wait);
            if (index != play->second.shown)
                moved = true;
            if (wait > 0 && (wait_ms < 0 || wait < wait_ms))
                wait_ms = wait;
        }
        return moved;
    }

    ID2D1Bitmap* bitmap(const std::string& path, int frame_index)
    {
        Texture& t = texture_entry(path);
        if (frame_index >= 0) {
            const GifHit hit = gif_find(path);
            if (hit.anim && hit.anim->animated && !hit.anim->canvases.empty()) {
                const int count = static_cast<int>(hit.anim->canvases.size());
                int index = frame_index;
                if (count > 0 && index >= count)
                    index %= count;
                if (t.bitmap && t.bitmap_frame == index)
                    return t.bitmap.Get();
                t.bitmap.Reset();
                const std::shared_ptr<Pixels>& cpu = hit.anim->canvases[static_cast<std::size_t>(index)];
                if (cpu && !cpu->px.empty()) {
                    rt->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(cpu->w), static_cast<UINT32>(cpu->h)),
                                     cpu->px.data(), static_cast<UINT32>(cpu->w) * 4u,
                                     D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                                                                              D2D1_ALPHA_MODE_PREMULTIPLIED)),
                                     &t.bitmap);
                }
                t.bitmap_frame = t.bitmap ? index : -2;
                t.failed = false;
                return t.bitmap.Get();
            }
        }
        if (t.bitmap || t.failed)
            return t.bitmap.Get();
        auto cpu = t.cpu ? t.cpu : decode(wic.Get(), path);
        if (cpu) {
            rt->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(cpu->w), static_cast<UINT32>(cpu->h)), cpu->px.data(),
                             static_cast<UINT32>(cpu->w) * 4u,
                             D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                                                                      D2D1_ALPHA_MODE_PREMULTIPLIED)),
                             &t.bitmap);
        }
        t.failed = !t.bitmap;
        t.bitmap_frame = t.bitmap ? -1 : -2;
        if (t.additive)
            t.cpu = std::move(cpu);
        else
            t.cpu.reset(); // the bitmap holds its own copy
        return t.bitmap.Get();
    }

    const Pixels* pixels(const std::string& path, int frame_index)
    {
        if (frame_index >= 0) {
            const GifHit hit = gif_find(path);
            if (hit.anim && hit.anim->animated && !hit.anim->canvases.empty()) {
                const int count = static_cast<int>(hit.anim->canvases.size());
                const int index = count > 0 ? frame_index % count : 0;
                return hit.anim->canvases[static_cast<std::size_t>(index)].get();
            }
        }
        Texture& t = texture_entry(path);
        t.additive = true;
        if (!t.cpu && !t.failed) {
            t.cpu = decode(wic.Get(), path);
            t.failed = !t.cpu;
        }
        return t.cpu.get();
    }

    void preload(const std::string& path)
    {
        const std::shared_ptr<const GifAnim> anim = gif_load(path);
        if (anim && anim->animated)
            return;
        Texture& t = texture_entry(path);
        if (!t.cpu && !t.bitmap && !t.failed) {
            t.cpu = decode(wic.Get(), path);
            t.failed = !t.cpu;
        }
    }

    void release(const std::string& path)
    {
        textures.erase(path);
        plays.erase(path);
        gif_erase(path);
        for (auto it = sdf_cache.begin(); it != sdf_cache.end();) {
            if (it->first.path == path)
                it = sdf_cache.erase(it);
            else
                ++it;
        }
    }

    ID2D1Bitmap* sdf_bitmap(const Command& cmd, uint32_t out_w, uint32_t out_h)
    {
        if (cmd.text.empty() || out_w == 0u || out_h == 0u || out_w > 4096u || out_h > 4096u)
            return nullptr;
        const SdfKey key{cmd.text,
                         float_bits(cmd.src_x), float_bits(cmd.src_y),
                         float_bits(cmd.src_w), float_bits(cmd.src_h),
                         out_w, out_h, cmd.rgba, float_bits(cmd.sdf_spread)};
        if (const auto it = sdf_cache.find(key); it != sdf_cache.end())
            return it->second.Get();
        const Pixels* p = pixels(cmd.text, -1);
        if (!p || p->w <= 0 || p->h <= 0 || p->px.empty())
            return nullptr;
        const float r_ch = static_cast<float>((cmd.rgba >> 24u) & 0xFFu);
        const float g_ch = static_cast<float>((cmd.rgba >> 16u) & 0xFFu);
        const float b_ch = static_cast<float>((cmd.rgba >> 8u) & 0xFFu);
        const float a_ch = static_cast<float>(cmd.rgba & 0xFFu) / 255.0f;
        const float scale = std::min(static_cast<float>(out_w) / cmd.src_w, static_cast<float>(out_h) / cmd.src_h);
        const float slope = std::max(0.5f, 2.0f * cmd.sdf_spread * scale);
        std::vector<uint32_t> out(static_cast<std::size_t>(out_w) * out_h, 0u);
        const auto sample_dist = [&](int ix, int iy) noexcept -> float {
            const int cx = std::clamp(ix, 0, p->w - 1);
            const int cy = std::clamp(iy, 0, p->h - 1);
            const uint32_t px = p->px[static_cast<std::size_t>(cy) * static_cast<std::size_t>(p->w) +
                                      static_cast<std::size_t>(cx)];
            // In PBGRA, both white+alpha SDFs and opaque grayscale SDFs carry the field in the R byte.
            return static_cast<float>((px >> 16u) & 0xFFu) / 255.0f;
        };
        for (uint32_t oy = 0u; oy < out_h; ++oy) {
            const float v = cmd.src_y + (static_cast<float>(oy) + 0.5f) * cmd.src_h / static_cast<float>(out_h) - 0.5f;
            const int j0 = static_cast<int>(std::floor(v));
            const float fy = v - static_cast<float>(j0);
            uint32_t* dst = out.data() + static_cast<std::size_t>(oy) * out_w;
            for (uint32_t ox = 0u; ox < out_w; ++ox) {
                const float u = cmd.src_x + (static_cast<float>(ox) + 0.5f) * cmd.src_w / static_cast<float>(out_w) - 0.5f;
                const int i0 = static_cast<int>(std::floor(u));
                const float fx = u - static_cast<float>(i0);
                const float d00 = sample_dist(i0, j0);
                const float d10 = sample_dist(i0 + 1, j0);
                const float d01 = sample_dist(i0, j0 + 1);
                const float d11 = sample_dist(i0 + 1, j0 + 1);
                const float d0 = d00 + (d10 - d00) * fx;
                const float d1 = d01 + (d11 - d01) * fx;
                const float d = d0 + (d1 - d0) * fy;
                const float t = std::clamp((d - 0.5f) * slope + 0.5f, 0.0f, 1.0f);
                const float cov = t * t * (3.0f - 2.0f * t);
                const float fa = cov * a_ch;
                const uint32_t pa = static_cast<uint32_t>(std::lround(fa * 255.0f)) & 0xFFu;
                const uint32_t pr = static_cast<uint32_t>(std::lround(r_ch * fa)) & 0xFFu;
                const uint32_t pg = static_cast<uint32_t>(std::lround(g_ch * fa)) & 0xFFu;
                const uint32_t pb = static_cast<uint32_t>(std::lround(b_ch * fa)) & 0xFFu;
                dst[ox] = (pa << 24u) | (pr << 16u) | (pg << 8u) | pb;
            }
        }
        ComPtr<ID2D1Bitmap> bmp;
        const auto bp = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(rt->CreateBitmap(D2D1::SizeU(out_w, out_h), out.data(), out_w * 4u, bp, &bmp)) || !bmp)
            return nullptr;
        if (sdf_cache.size() >= 256u)
            sdf_cache.clear();
        auto& slot = sdf_cache[key];
        slot = std::move(bmp);
        return slot.Get();
    }

    IDWriteTextFormat* format(int32_t font, float px)
    {
        const ResolvedFont face = resolve_font(font);
        auto& slot = formats[{face.cache_id, px}];
        if (slot)
            return slot.Get();
        if (FAILED(dw->CreateTextFormat(face.family.c_str(), face.collection.Get(), face.weight, face.style,
                                        face.stretch, px, L"en-us", &slot))) {
            return nullptr;
        }
        slot->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        if (formats.size() > 512u) {
            // Plenty for any menu; animated sizes would otherwise grow the cache without end.
            // A missing custom id is cached as font 0, so a later registration of that id is not poisoned.
            ComPtr<IDWriteTextFormat> keep = slot;
            formats.clear();
            formats[{face.cache_id, px}] = keep;
            return keep.Get();
        }
        return slot.Get();
    }

    bool add_light(const Command& cmd, std::chrono::steady_clock::time_point now)
    {
        const Pixels* p = pixels(cmd.text, take_frame(cmd, now));
        if (!p)
            return true;
        // What is drawn so far lands in the picture, the light goes on top, then drawing goes on.
        if (FAILED(rt->EndDraw()))
            return false;
        {
            const WICRect all{0, 0, static_cast<INT>(width), static_cast<INT>(height)};
            ComPtr<IWICBitmapLock> lock;
            UINT stride = 0;
            UINT size = 0;
            BYTE* bits = nullptr;
            if (SUCCEEDED(picture->Lock(&all, WICBitmapLockWrite, &lock)) && SUCCEEDED(lock->GetStride(&stride)) &&
                SUCCEEDED(lock->GetDataPointer(&size, &bits)) && bits) {
                add_image(bits, stride, static_cast<int>(width), static_cast<int>(height), *p, cmd.x, cmd.y, cmd.w,
                          cmd.h, cmd.rgba);
            }
        }
        rt->BeginDraw();
        return true;
    }

    void paint(const std::vector<Command>& commands, std::chrono::steady_clock::time_point now)
    {
        anim_wait_ = -1;
        const float w = static_cast<float>(width);
        const float h = static_cast<float>(height);
        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
        int layers = 0;
        for (const Command& cmd : commands) {
            switch (cmd.kind) {
            case Kind::mask_begin: {
                // What follows, up to the mask end, is drawn through the grid's opacity, smoothly stretched.
                const UINT32 mw = cmd.mask_w;
                const UINT32 mh = cmd.mask_h;
                if (!mw || !mh || cmd.mask.size() != static_cast<std::size_t>(mw) * mh)
                    break;
                std::vector<uint32_t> px(cmd.mask.size());
                for (std::size_t i = 0; i < px.size(); ++i)
                    px[i] = static_cast<uint32_t>(cmd.mask[i]) * 0x01010101u; // premultiplied white
                ComPtr<ID2D1Bitmap> bmp;
                ComPtr<ID2D1BitmapBrush> mask;
                ComPtr<ID2D1Layer> layer;
                const auto bp = D2D1::BitmapProperties(
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
                if (SUCCEEDED(rt->CreateBitmap(D2D1::SizeU(mw, mh), px.data(), mw * 4u, bp, &bmp)) &&
                    SUCCEEDED(rt->CreateBitmapBrush(
                        bmp.Get(),
                        D2D1::BitmapBrushProperties(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP,
                                                    D2D1_BITMAP_INTERPOLATION_MODE_LINEAR),
                        &mask)) &&
                    SUCCEEDED(rt->CreateLayer(&layer))) {
                    mask->SetTransform(D2D1::Matrix3x2F::Scale(w / static_cast<float>(mw), h / static_cast<float>(mh)));
                    rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                                        D2D1::IdentityMatrix(), 1.0f, mask.Get(),
                                                        D2D1_LAYER_OPTIONS_NONE),
                                  layer.Get());
                    ++layers;
                }
                break;
            }
            case Kind::mask_end:
                if (layers > 0) {
                    rt->PopLayer();
                    --layers;
                }
                break;
            case Kind::image_additive:
                if (layers == 0 && !add_light(cmd, now)) {
                    rt.Reset();
                    return;
                }
                break;
            case Kind::image: {
                const int index = take_frame(cmd, now);
                ID2D1Bitmap* bmp = cmd.text.empty() ? nullptr : bitmap(cmd.text, index);
                if (!bmp)
                    break;
                const D2D1_SIZE_F sz = bmp->GetSize();
                const float x = cmd.x * w;
                const float y = cmd.y * h;
                const float bw = cmd.w * w;
                const float bh = cmd.h > 0.0f ? cmd.h * h : sz.width > 0.0f ? bw * sz.height / sz.width : 0.0f;
                rt->DrawBitmap(bmp, D2D1::RectF(x, y, x + bw, y + bh), static_cast<float>(cmd.rgba & 0xFFu) / 255.0f,
                               D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                break;
            }
            case Kind::image_part: {
                ID2D1Bitmap* bmp = cmd.text.empty() ? nullptr : bitmap(cmd.text, -1);
                if (!bmp)
                    break;
                const D2D1_SIZE_F sz = bmp->GetSize();
                const float sx0 = std::clamp(cmd.src_x, 0.0f, sz.width);
                const float sy0 = std::clamp(cmd.src_y, 0.0f, sz.height);
                const float sx1 = std::clamp(cmd.src_x + cmd.src_w, 0.0f, sz.width);
                const float sy1 = std::clamp(cmd.src_y + cmd.src_h, 0.0f, sz.height);
                if (sx1 <= sx0 || sy1 <= sy0)
                    break;
                const float x = cmd.x * w;
                const float y = cmd.y * h;
                const float bw = cmd.w * w;
                const float bh = cmd.h > 0.0f ? cmd.h * h : bw * (cmd.src_h / cmd.src_w);
                if (bw <= 0.0f || bh <= 0.0f)
                    break;
                rt->DrawBitmap(bmp, D2D1::RectF(x, y, x + bw, y + bh), static_cast<float>(cmd.rgba & 0xFFu) / 255.0f,
                               D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, D2D1::RectF(sx0, sy0, sx1, sy1));
                break;
            }
            case Kind::image_part_sdf: {
                const float x = cmd.x * w;
                const float y = cmd.y * h;
                const float bw = cmd.w * w;
                const float bh = cmd.h * h;
                const int dw_i = static_cast<int>(std::lround(bw));
                const int dh_i = static_cast<int>(std::lround(bh));
                if (dw_i <= 0 || dh_i <= 0 || dw_i > 4096 || dh_i > 4096)
                    break;
                ID2D1Bitmap* bmp = sdf_bitmap(cmd, static_cast<uint32_t>(dw_i), static_cast<uint32_t>(dh_i));
                if (!bmp)
                    break;
                rt->DrawBitmap(bmp, D2D1::RectF(x, y, x + bw, y + bh), 1.0f,
                               D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                break;
            }
            case Kind::line:
                if (cmd.points.size() == 4u) {
                    brush->SetColor(colour(cmd.rgba));
                    rt->DrawLine(D2D1::Point2F(cmd.points[0] * w, cmd.points[1] * h),
                                 D2D1::Point2F(cmd.points[2] * w, cmd.points[3] * h), brush.Get(),
                                 std::max(0.5f, cmd.w * h));
                }
                break;
            case Kind::polygon: {
                if (cmd.points.size() < 6u)
                    break;
                ComPtr<ID2D1PathGeometry> geometry;
                ComPtr<ID2D1GeometrySink> sink;
                if (FAILED(d2d->CreatePathGeometry(&geometry)) || FAILED(geometry->Open(&sink)))
                    break;
                sink->BeginFigure(D2D1::Point2F(cmd.points[0] * w, cmd.points[1] * h), D2D1_FIGURE_BEGIN_FILLED);
                for (std::size_t i = 2; i + 1 < cmd.points.size(); i += 2)
                    sink->AddLine(D2D1::Point2F(cmd.points[i] * w, cmd.points[i + 1] * h));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                if (SUCCEEDED(sink->Close())) {
                    brush->SetColor(colour(cmd.rgba));
                    rt->FillGeometry(geometry.Get(), brush.Get());
                }
                break;
            }
            case Kind::rect:
                brush->SetColor(colour(cmd.rgba));
                rt->FillRectangle(D2D1::RectF(cmd.x * w, cmd.y * h, (cmd.x + cmd.w) * w, (cmd.y + cmd.h) * h),
                                  brush.Get());
                break;
            case Kind::text: {
                const float px = std::max(6.0f, cmd.size_or_opacity * h);
                IDWriteTextFormat* fmt = format(cmd.font, px);
                if (!fmt)
                    break;
                fmt->SetTextAlignment(cmd.align == VISE_TEXT_ALIGN_CENTER ? DWRITE_TEXT_ALIGNMENT_CENTER
                                      : cmd.align == VISE_TEXT_ALIGN_RIGHT ? DWRITE_TEXT_ALIGNMENT_TRAILING
                                                                           : DWRITE_TEXT_ALIGNMENT_LEADING);
                const float x = cmd.x * w;
                const float y = cmd.y * h;
                const D2D1_RECT_F box = cmd.align == VISE_TEXT_ALIGN_CENTER ? D2D1::RectF(x - w, y, x + w, y + px * 2.0f)
                                        : cmd.align == VISE_TEXT_ALIGN_RIGHT ? D2D1::RectF(x - w, y, x, y + px * 2.0f)
                                                                             : D2D1::RectF(x, y, x + w, y + px * 2.0f);
                const std::wstring text = widen(cmd.text);
                brush->SetColor(colour(cmd.rgba));
                rt->DrawText(text.c_str(), static_cast<UINT32>(text.size()), fmt, box, brush.Get());
                break;
            }
            }
        }
        while (layers-- > 0)
            rt->PopLayer();
        if (FAILED(rt->EndDraw()))
            rt.Reset();
    }

    // The picture as straight-alpha RGBA8, tight rows.
    bool read_back()
    {
        const WICRect all{0, 0, static_cast<INT>(width), static_cast<INT>(height)};
        ComPtr<IWICBitmapLock> lock;
        UINT stride = 0;
        UINT size = 0;
        BYTE* bits = nullptr;
        if (FAILED(picture->Lock(&all, WICBitmapLockRead, &lock)) || FAILED(lock->GetStride(&stride)) ||
            FAILED(lock->GetDataPointer(&size, &bits)) || !bits) {
            return false;
        }
        try {
            rgba.resize(static_cast<std::size_t>(width) * height * 4u);
        } catch (...) {
            return false;
        }
        for (uint32_t y = 0; y < height; ++y) {
            const auto* src = reinterpret_cast<const uint32_t*>(bits + static_cast<std::size_t>(y) * stride);
            uint8_t* dst = rgba.data() + static_cast<std::size_t>(y) * width * 4u;
            for (uint32_t x = 0; x < width; ++x, dst += 4) {
                const uint32_t p = src[x];
                const uint32_t a = p >> 24u;
                if (a == 0u) {
                    std::memset(dst, 0, 4);
                    continue;
                }
                uint32_t b = p & 0xFFu;
                uint32_t g = (p >> 8u) & 0xFFu;
                uint32_t r = (p >> 16u) & 0xFFu;
                if (a != 255u) {
                    r = std::min(255u, (r * 255u + a / 2u) / a);
                    g = std::min(255u, (g * 255u + a / 2u) / a);
                    b = std::min(255u, (b * 255u + a / 2u) / a);
                }
                dst[0] = static_cast<uint8_t>(r);
                dst[1] = static_cast<uint8_t>(g);
                dst[2] = static_cast<uint8_t>(b);
                dst[3] = static_cast<uint8_t>(a);
            }
        }
        return true;
    }
};

ViceHookRaster::~ViceHookRaster()
{
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    wake_.notify_all();
    // stop() joins; a thread still here at process exit is already gone.
    if (thread_.joinable())
        thread_.detach();
}

bool ViceHookRaster::start(SinkFn sink, void* sink_ctx)
{
    if (running())
        return true;
    if (!sink)
        return false;
    {
        std::lock_guard lock(mutex_);
        quit_ = false;
        frame_ready_ = false;
        sink_ = sink;
        sink_ctx_ = sink_ctx;
    }
    has_content_.store(false, std::memory_order_release);
    delivered_.store(false, std::memory_order_release);
    refused_.store(false, std::memory_order_release);
    ready_.store(0);
    try {
        impl_ = std::make_shared<Impl>();
        thread_ = std::thread([this] {
            const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            if (!impl_->init()) {
                impl_.reset();
                if (SUCCEEDED(co))
                    CoUninitialize();
                ready_.store(-1);
                ready_.notify_one();
                return;
            }
            running_.store(true, std::memory_order_release);
            ready_.store(1);
            ready_.notify_one();
            thread_main();
            impl_.reset();
            if (SUCCEEDED(co))
                CoUninitialize();
        });
    } catch (...) {
        return false;
    }
    ready_.wait(0);
    if (ready_.load() < 0) {
        thread_.join();
        return false;
    }
    return true;
}

void ViceHookRaster::stop() noexcept
{
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable() && thread_.get_id() != std::this_thread::get_id())
        thread_.join();
    running_.store(false, std::memory_order_release);
    has_content_.store(false, std::memory_order_release);
    delivered_.store(false, std::memory_order_release);
    std::lock_guard lock(mutex_);
    next_.clear();
    releases_.clear();
    frame_ready_ = false;
}

void ViceHookRaster::set_viewport(uint32_t width, uint32_t height) noexcept
{
    if (width == 0u || height == 0u || width > kMaxPictureDim || height > kMaxPictureDim)
        return;
    {
        std::lock_guard lock(mutex_);
        if (width == width_ && height == height_)
            return;
        width_ = width;
        height_ = height;
        frame_ready_ = true;
    }
    wake_.notify_one();
}

void ViceHookRaster::submit(std::vector<Command> commands) noexcept
{
    const bool content = !commands.empty();
    has_content_.store(content, std::memory_order_release);
    if (!content)
        delivered_.store(false, std::memory_order_release);
    {
        std::lock_guard lock(mutex_);
        next_ = std::move(commands);
        frame_ready_ = true;
    }
    wake_.notify_one();
}

bool ViceHookRaster::showing() const noexcept
{
    return has_content_.load(std::memory_order_acquire) && delivered_.load(std::memory_order_acquire);
}

void ViceHookRaster::preload(std::vector<std::string> utf8_paths) noexcept
{
    if (utf8_paths.empty())
        return;
    try {
        std::lock_guard lock(mutex_);
        for (auto& path : utf8_paths) {
            if (releases_.size() >= CompatOverlayState::max_textures)
                break;
            releases_.push_back("+" + std::move(path));
        }
    } catch (...) {
        return;
    }
    wake_.notify_one();
}

void ViceHookRaster::release(std::string utf8_path) noexcept
{
    if (utf8_path.empty())
        return;
    try {
        std::lock_guard lock(mutex_);
        if (releases_.size() >= 2 * CompatOverlayState::max_textures)
            return;
        releases_.push_back("-" + std::move(utf8_path));
    } catch (...) {
        return;
    }
    wake_.notify_one();
}

void ViceHookRaster::thread_main() noexcept
{
    Impl& impl = *impl_;
    std::vector<Command> painted;
    bool painted_valid = false;
    int wait_ms = -1;
    for (;;) {
        std::vector<Command> frame;
        std::vector<std::string> requests;
        uint32_t w = 0u;
        uint32_t h = 0u;
        bool have_frame = false;
        SinkFn sink = nullptr;
        void* sink_ctx = nullptr;
        try {
            std::unique_lock lock(mutex_);
            const auto ready = [&] { return quit_ || frame_ready_ || !releases_.empty(); };
            bool timed_out = false;
            if (wait_ms < 0) {
                wake_.wait(lock, ready);
            } else {
                timed_out = !wake_.wait_for(lock, std::chrono::milliseconds(wait_ms), ready);
            }
            if (quit_)
                return;
            requests.swap(releases_);
            if (frame_ready_) {
                frame_ready_ = false;
                frame = next_; // keep next_: a resize repaints it
                have_frame = true;
            } else if (timed_out && requests.empty()) {
                frame = next_;
                have_frame = true;
            }
            w = width_;
            h = height_;
            sink = sink_;
            sink_ctx = sink_ctx_;
            lock.unlock();
            for (const auto& request : requests) {
                const std::string path = request.substr(1);
                if (request[0] == '-') {
                    impl.release(path);
                    if (painted_valid)
                        painted_valid = false; // repaint: a released texture may be on screen
                } else {
                    impl.preload(path);
                }
            }
            if (!have_frame)
                continue;
            if (frame.empty()) {
                painted_valid = false; // nothing to show; the next frame is painted afresh
                wait_ms = -1;
                continue;
            }
            if (w == 0u || h == 0u) {
                wait_ms = -1;
                continue;
            }
            const auto now = std::chrono::steady_clock::now();
            const bool resized = w != impl.width || h != impl.height || !impl.rt;
            int peek_wait = -1;
            const bool moved = impl.animation_moved(frame, now, peek_wait);
            if (!resized && painted_valid && showing() && !refused() && frame == painted && !moved) {
                wait_ms = peek_wait;
                continue;
            }
            if (impl.resize(w, h))
                impl.paint(frame, now);
            if (!impl.rt || !impl.read_back()) {
                refused_.store(true, std::memory_order_release);
                wait_ms = -1;
                continue;
            }
            if (!has_content_.load(std::memory_order_acquire)) {
                wait_ms = -1;
                continue; // closed while painting
            }
            if (sink(sink_ctx, impl.rgba.data(), impl.width, impl.height) != 0) {
                refused_.store(false, std::memory_order_release);
                delivered_.store(true, std::memory_order_release);
                painted = frame;
                painted_valid = true;
                wait_ms = impl.anim_wait_;
            } else {
                refused_.store(true, std::memory_order_release);
                wait_ms = -1;
            }
        } catch (...) {
            impl.rt.Reset();
            refused_.store(true, std::memory_order_release);
            painted_valid = false;
            wait_ms = -1;
        }
    }
}

bool ViceHookRaster::paint_once(const std::vector<Command>& commands, uint32_t width, uint32_t height,
                                std::vector<uint8_t>& out_rgba)
{
    if (width == 0u || height == 0u || width > kMaxPictureDim || height > kMaxPictureDim)
        return false;
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool ok = false;
    {
        Impl impl;
        if (impl.init() && impl.resize(width, height)) {
            impl.paint(commands, std::chrono::steady_clock::now());
            if (impl.rt && impl.read_back()) {
                out_rgba = std::move(impl.rgba);
                ok = true;
            }
        }
    }
    if (SUCCEEDED(co))
        CoUninitialize();
    return ok;
}

float ViceHookRaster::measure_text_width(std::string_view utf8, float size,
                                         float viewport_w, float viewport_h, int font) noexcept
{
    if (utf8.empty() || !std::isfinite(size) || size <= 0.0f || size > 1.0e6f ||
        !std::isfinite(viewport_w) || !std::isfinite(viewport_h) ||
        viewport_w < 1.0f || viewport_h < 1.0f) {
        return 0.0f;
    }
    try {
        const int n = MultiByteToWideChar(
            CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
        if (n <= 0)
            return 0.0f;
        std::wstring wide(static_cast<std::size_t>(n), L'\0');
        MultiByteToWideChar(
            CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), n);

        const ComPtr<IDWriteFactory> dw = shared_dwrite();
        if (!dw)
            return 0.0f;
        const float px = std::max(6.0f, size * viewport_h);
        const ResolvedFont face = resolve_font(font);
        ComPtr<IDWriteTextFormat> fmt;
        if (FAILED(dw->CreateTextFormat(face.family.c_str(), face.collection.Get(), face.weight, face.style,
                                        face.stretch, px, L"en-us", &fmt))) {
            return 0.0f;
        }
        (void)fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        ComPtr<IDWriteTextLayout> layout;
        if (FAILED(dw->CreateTextLayout(wide.c_str(), static_cast<UINT32>(wide.size()), fmt.Get(),
                                        1.0e6f, px * 2.0f, &layout))) {
            return 0.0f;
        }
        DWRITE_TEXT_METRICS metrics{};
        if (FAILED(layout->GetMetrics(&metrics)))
            return 0.0f;
        const float width = metrics.widthIncludingTrailingWhitespace / viewport_w;
        return std::isfinite(width) && width > 0.0f ? width : 0.0f;
    } catch (...) {
        return 0.0f;
    }
}

} // namespace vise::compat
