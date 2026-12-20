#include "spatial_audio.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <numbers>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <xaudio2.h>
#endif

namespace vise::luau {
namespace {

std::uint16_t read_u16(std::span<const std::uint8_t> bytes, std::size_t at) noexcept
{
    return static_cast<std::uint16_t>(bytes[at] | (bytes[at + 1u] << 8));
}

std::uint32_t read_u32(std::span<const std::uint8_t> bytes, std::size_t at) noexcept
{
    return static_cast<std::uint32_t>(read_u16(bytes, at)) |
           (static_cast<std::uint32_t>(read_u16(bytes, at + 2u)) << 16);
}

bool is_tag(std::span<const std::uint8_t> bytes, std::size_t at, const char (&tag)[5]) noexcept
{
    return std::memcmp(bytes.data() + at, tag, 4u) == 0;
}

// WAVE_FORMAT_EXTENSIBLE's sub-format GUIDs for PCM and float share all but
// their first two bytes, which hold the plain format tag.
constexpr std::array<std::uint8_t, 14> kSubFormatTail = {0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80,
                                                         0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71};

constexpr double kPi = std::numbers::pi;
// How far a sound fully to one side leans: the far ear still hears a little.
constexpr double kPanWidth = 0.9;
// Closer than this on the ground, a sound has no side.
constexpr double kNoSide = 0.25;
// The low-pass from `inner` to `outer`: open, then down to 2.5 kHz.
constexpr double kOpenHz = 20000.0;
constexpr double kFarHz = 2500.0;

} // namespace

std::optional<PcmFormat> parse_wav(std::span<const std::uint8_t> file) noexcept
{
    if (file.size() < 12u || !is_tag(file, 0u, "RIFF") || !is_tag(file, 8u, "WAVE"))
        return std::nullopt;
    // The RIFF size may say more or less than the file holds: the chunks are what count.
    std::optional<PcmFormat> format;
    std::size_t at = 12u;
    while (file.size() - at >= 8u) {
        const std::uint32_t size = read_u32(file, at + 4u);
        const std::size_t body = at + 8u;
        const std::size_t left = file.size() - body;
        if (size > left)
            return std::nullopt;
        if (is_tag(file, at, "fmt ")) {
            if (format || size < 16u)
                return std::nullopt;
            PcmFormat f;
            std::uint16_t tag = read_u16(file, body);
            f.channels = read_u16(file, body + 2u);
            f.sample_rate = read_u32(file, body + 4u);
            f.block_align = read_u16(file, body + 12u);
            f.bits = read_u16(file, body + 14u);
            if (tag == 0xFFFEu) {
                if (size < 40u || read_u16(file, body + 16u) < 22u ||
                    std::memcmp(file.data() + body + 26u, kSubFormatTail.data(), kSubFormatTail.size()) != 0)
                    return std::nullopt;
                tag = read_u16(file, body + 24u);
            }
            if (tag == 1u && (f.bits == 8u || f.bits == 16u))
                f.is_float = false;
            else if (tag == 3u && f.bits == 32u)
                f.is_float = true;
            else
                return std::nullopt;
            if (f.channels < 1u || f.channels > 2u || f.sample_rate < 1000u || f.sample_rate > 200000u ||
                static_cast<unsigned>(f.block_align) != static_cast<unsigned>(f.channels) * (f.bits / 8u))
                return std::nullopt;
            format = f;
        } else if (is_tag(file, at, "data")) {
            if (!format)
                return std::nullopt;
            PcmFormat f = *format;
            f.data_offset = body;
            f.data_bytes = size - size % f.block_align;
            if (f.data_bytes == 0u)
                return std::nullopt;
            return f;
        }
        // A chunk of an odd size is followed by a pad byte.
        const std::size_t step = static_cast<std::size_t>(size) + (size & 1u);
        if (step > left)
            break;
        at = body + step;
    }
    return std::nullopt;
}

SpatialMix spatial_mix(const Ears& ears, double x, double y, double z, const Reach& reach) noexcept
{
    SpatialMix mix;
    const bool usable = std::isfinite(ears.x) && std::isfinite(ears.y) && std::isfinite(ears.z) &&
                        std::isfinite(ears.heading) && std::isfinite(x) && std::isfinite(y) && std::isfinite(z) &&
                        std::isfinite(reach.inner) && std::isfinite(reach.outer) && std::isfinite(reach.volume) &&
                        reach.inner > 0.0 && reach.outer > reach.inner && reach.volume >= 0.0;
    const double dx = x - ears.x;
    const double dy = y - ears.y;
    const double flat = usable ? std::hypot(dx, dy) : 0.0;
    const double distance = usable ? std::hypot(flat, z - ears.z) : 0.0;
    if (!usable || !std::isfinite(distance)) {
        mix.gain = 0.0f;
        return mix;
    }

    // Facing and right-hand directions for the game's heading in radians (0 = +Y, pi/2 = -X).
    const double heading = ears.heading;
    double side = 0.0;
    double ahead = 1.0;
    if (flat > kNoSide) {
        side = (dx * std::cos(heading) + dy * std::sin(heading)) / flat;
        ahead = (-dx * std::sin(heading) + dy * std::cos(heading)) / flat;
    }
    const double angle = (std::clamp(side, -1.0, 1.0) * kPanWidth + 1.0) * kPi / 4.0;
    mix.left = static_cast<float>(std::cos(angle));
    mix.right = static_cast<float>(std::sin(angle));

    double gain = 1.0;
    if (distance >= reach.outer) {
        gain = 0.0;
    } else if (distance > reach.inner) {
        gain = reach.inner / distance;
        // The last quarter of the way fades to nothing, so a sound never stops at a step.
        const double fade_from = reach.outer - 0.25 * (reach.outer - reach.inner);
        if (distance > fade_from)
            gain *= (reach.outer - distance) / (reach.outer - fade_from);
    }
    const double t = std::clamp((distance - reach.inner) / (reach.outer - reach.inner), 0.0, 1.0);
    double cutoff = kOpenHz * std::pow(kFarHz / kOpenHz, t);
    if (ahead < 0.0) {
        cutoff *= 1.0 + 0.4 * ahead;
        gain *= 1.0 + 0.15 * ahead;
    }
    mix.gain = static_cast<float>(gain * reach.volume);
    mix.cutoff_hz = static_cast<float>(cutoff);
    return mix;
}

float filter_frequency(float cutoff_hz, std::uint32_t sample_rate) noexcept
{
    if (sample_rate == 0u)
        return 1.0f;
    if (!(cutoff_hz > 0.0f))
        return 0.0f;
    if (static_cast<double>(cutoff_hz) * 6.0 >= static_cast<double>(sample_rate))
        return 1.0f;
    return static_cast<float>(2.0 * std::sin(kPi * static_cast<double>(cutoff_hz) / sample_rate));
}

#ifdef _WIN32
namespace {

using CreateWithVersionFn = HRESULT(WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR, DWORD);
using CreateFn = HRESULT(WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR);
using IncrementMtaFn = HRESULT(WINAPI*)(void**);

struct XAudio2Api {
    CreateWithVersionFn create_with_version = nullptr;
    CreateFn create = nullptr;
};

XAudio2Api xaudio2_api;

template <class Fn>
void find(HMODULE module, const char* name, Fn& out) noexcept
{
    out = reinterpret_cast<Fn>(reinterpret_cast<void*>(::GetProcAddress(module, name)));
}

BOOL WINAPI load_xaudio2_once(PINIT_ONCE, PVOID, PVOID*) noexcept
{
    // XAudio2 opens the sound device through COM: make sure the process has a
    // multithreaded apartment, which every thread without COM of its own then
    // belongs to. Both modules stay loaded for the life of the process, like
    // winmm.dll, and the apartment is never let go of.
    if (const HMODULE ole = ::LoadLibraryExW(L"ole32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        IncrementMtaFn increment = nullptr;
        find(ole, "CoIncrementMTAUsage", increment);
        if (increment != nullptr) {
            void* cookie = nullptr;
            (void)increment(&cookie);
        }
    }
    if (const HMODULE xaudio2 = ::LoadLibraryExW(L"xaudio2_9.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        find(xaudio2, "XAudio2CreateWithVersionInfo", xaudio2_api.create_with_version);
        find(xaudio2, "XAudio2Create", xaudio2_api.create);
    }
    return TRUE;
}

const XAudio2Api& xaudio2() noexcept
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    ::InitOnceExecuteOnce(&once, load_xaudio2_once, nullptr, nullptr);
    return xaudio2_api;
}

// Told when the sound device goes away (headphones pulled out): the players
// open again, on the new default device, at the next sound.
class EngineEvents final : public IXAudio2EngineCallback {
public:
    std::atomic<bool> broken{false};

    void STDMETHODCALLTYPE OnProcessingPassStart() noexcept override {}
    void STDMETHODCALLTYPE OnProcessingPassEnd() noexcept override {}
    void STDMETHODCALLTYPE OnCriticalError(HRESULT) noexcept override { broken.store(true); }
};

struct Sound {
    std::uint32_t id = 0;
    const void* owner = nullptr;
    IXAudio2SourceVoice* voice = nullptr;
    std::vector<std::uint8_t> wav; // XAudio2 reads the samples from here while it plays
    PcmFormat format;
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    Reach reach;
    bool looping = false;
    float gain_scale = 1.0f;
    float pitch = 1.0f;
};

constexpr float kLoopMaxFreqRatio = 4.0f;

float sanitize_gain_scale(float gain) noexcept
{
    if (!std::isfinite(gain) || gain <= 0.0f)
        return 0.0f;
    return std::min(gain, 4.0f);
}

float sanitize_pitch_ratio(float ratio) noexcept
{
    if (!std::isfinite(ratio))
        return 1.0f;
    return std::clamp(ratio, 0.25f, kLoopMaxFreqRatio);
}

struct Players {
    SRWLOCK lock = SRWLOCK_INIT;
    IXAudio2* engine = nullptr;
    IXAudio2MasteringVoice* master = nullptr;
    EngineEvents events;
    UINT32 out_channels = 0;
    UINT32 out_rate = 0;
    ULONGLONG retry_after = 0; // no device: try again from this tick count
    std::vector<Sound> sounds;
    std::vector<std::pair<const void*, Ears>> ears;
    std::uint32_t next_id = 1;
};

// Never freed, like the decoded sounds of vise.audio.play: XAudio2 may still
// be reading a sound's samples while the process ends.
Players& players() noexcept
{
    static Players& p = *new Players;
    return p;
}

class Locked {
public:
    Locked() noexcept : p(players()) { ::AcquireSRWLockExclusive(&p.lock); }
    ~Locked() { ::ReleaseSRWLockExclusive(&p.lock); }
    Locked(const Locked&) = delete;
    Locked& operator=(const Locked&) = delete;

    Players& p;
};

void close_players(Players& p) noexcept
{
    for (Sound& s : p.sounds)
        s.voice->DestroyVoice();
    p.sounds.clear();
    if (p.master != nullptr)
        p.master->DestroyVoice();
    p.master = nullptr;
    if (p.engine != nullptr) {
        p.engine->UnregisterForCallbacks(&p.events);
        p.engine->Release();
    }
    p.engine = nullptr;
}

bool open_players(Players& p) noexcept
{
    if (p.engine != nullptr && !p.events.broken.load())
        return true;
    if (p.engine != nullptr)
        close_players(p);
    const ULONGLONG now = ::GetTickCount64();
    if (now < p.retry_after)
        return false;
    // With no sound device, one try every few seconds is enough.
    p.retry_after = now + 3000u;

    const XAudio2Api& api = xaudio2();
    IXAudio2* engine = nullptr;
    HRESULT hr = E_FAIL;
    if (api.create_with_version != nullptr)
        hr = api.create_with_version(&engine, 0u, XAUDIO2_DEFAULT_PROCESSOR, NTDDI_VERSION);
    else if (api.create != nullptr)
        hr = api.create(&engine, 0u, XAUDIO2_DEFAULT_PROCESSOR);
    if (FAILED(hr) || engine == nullptr)
        return false;
    IXAudio2MasteringVoice* master = nullptr;
    hr = engine->CreateMasteringVoice(&master, XAUDIO2_DEFAULT_CHANNELS, XAUDIO2_DEFAULT_SAMPLERATE, 0u, nullptr,
                                      nullptr, AudioCategory_GameEffects);
    if (FAILED(hr) || master == nullptr) {
        engine->Release();
        return false;
    }
    XAUDIO2_VOICE_DETAILS details{};
    master->GetVoiceDetails(&details);
    if (details.InputChannels == 0u || details.InputChannels > XAUDIO2_MAX_AUDIO_CHANNELS) {
        master->DestroyVoice();
        engine->Release();
        return false;
    }
    p.events.broken.store(false);
    if (FAILED(engine->RegisterForCallbacks(&p.events))) {
        master->DestroyVoice();
        engine->Release();
        return false;
    }
    p.engine = engine;
    p.master = master;
    p.out_channels = details.InputChannels;
    p.out_rate = details.InputSampleRate;
    p.retry_after = 0;
    return true;
}

// Lets go of sounds that have played to the end, and of everything when the device went away.
void reap(Players& p) noexcept
{
    if (p.engine == nullptr)
        return;
    if (p.events.broken.load()) {
        close_players(p);
        return;
    }
    std::erase_if(p.sounds, [](Sound& s) {
        XAUDIO2_VOICE_STATE state{};
        s.voice->GetState(&state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
        if (state.BuffersQueued != 0u)
            return false;
        s.voice->DestroyVoice();
        return true;
    });
}

const Ears* ears_of(const Players& p, const void* owner) noexcept
{
    for (const auto& [who, ears] : p.ears) {
        if (who == owner)
            return &ears;
    }
    return nullptr;
}

void apply(const Players& p, Sound& s) noexcept
{
    const Ears* ears = ears_of(p, s.owner);
    const SpatialMix mix = spatial_mix(ears != nullptr ? *ears : Ears{s.x, s.y, s.z, 0.0}, s.x, s.y, s.z, s.reach);
    // Rows are output channels, columns the sound's channels. Front left and
    // right come first in every speaker layout; a stereo sound is heard as one.
    std::array<float, 2u * XAUDIO2_MAX_AUDIO_CHANNELS> matrix{};
    const UINT32 in = s.format.channels;
    const float share = in == 2u ? 0.70710677f : 1.0f;
    for (UINT32 c = 0; c < in; ++c) {
        if (p.out_channels == 1u) {
            matrix[c] = share;
        } else {
            matrix[c] = mix.left * share;
            matrix[in + c] = mix.right * share;
        }
    }
    s.voice->SetOutputMatrix(nullptr, in, p.out_channels, matrix.data());
    s.voice->SetVolume(mix.gain * s.gain_scale);
    if (s.looping)
        s.voice->SetFrequencyRatio(s.pitch);
    const XAUDIO2_FILTER_PARAMETERS filter{LowPassFilter, filter_frequency(mix.cutoff_hz, p.out_rate), 1.0f};
    s.voice->SetFilterParameters(&filter);
}

Sound* find_sound(Players& p, const void* owner, std::uint32_t id) noexcept
{
    for (Sound& s : p.sounds) {
        if (s.id == id && s.owner == owner)
            return &s;
    }
    return nullptr;
}

} // namespace

bool spatial_audio_available() noexcept
{
    Locked locked;
    return open_players(locked.p);
}

bool spatial_has_room(std::size_t needed) noexcept
{
    if (needed == 0u || needed > max_spatial_sounds)
        return false;
    Locked locked;
    reap(locked.p);
    return locked.p.sounds.size() <= max_spatial_sounds - needed;
}

namespace {

std::uint32_t start_voice(const void* owner, std::vector<std::uint8_t> wav, double x, double y, double z,
                          const Reach& reach, bool looping, float gain_scale, float frequency_ratio) noexcept
{
    const std::optional<PcmFormat> format = parse_wav(wav);
    if (!format || format->data_bytes > 0xFFFFFFFFu)
        return 0u;
    Locked locked;
    Players& p = locked.p;
    reap(p);
    if (p.sounds.size() >= max_spatial_sounds || !open_players(p))
        return 0u;
    try {
        p.sounds.reserve(max_spatial_sounds);
    } catch (...) {
        return 0u;
    }

    WAVEFORMATEX wave{};
    wave.wFormatTag = format->is_float ? WAVE_FORMAT_IEEE_FLOAT : WAVE_FORMAT_PCM;
    wave.nChannels = format->channels;
    wave.nSamplesPerSec = format->sample_rate;
    wave.nBlockAlign = format->block_align;
    wave.nAvgBytesPerSec = format->sample_rate * format->block_align;
    wave.wBitsPerSample = format->bits;
    IXAudio2SourceVoice* voice = nullptr;
    const float max_freq = looping ? kLoopMaxFreqRatio : XAUDIO2_DEFAULT_FREQ_RATIO;
    if (FAILED(p.engine->CreateSourceVoice(&voice, &wave, XAUDIO2_VOICE_USEFILTER, max_freq, nullptr, nullptr,
                                           nullptr)) ||
        voice == nullptr)
        return 0u;

    Sound& s = p.sounds.emplace_back();
    s.id = p.next_id;
    p.next_id = p.next_id == 0xFFFFFFFFu ? 1u : p.next_id + 1u;
    s.owner = owner;
    s.voice = voice;
    s.wav = std::move(wav);
    s.format = *format;
    s.x = x;
    s.y = y;
    s.z = z;
    s.reach = reach;
    s.looping = looping;
    s.gain_scale = looping ? sanitize_gain_scale(gain_scale) : 1.0f;
    s.pitch = looping ? sanitize_pitch_ratio(frequency_ratio) : 1.0f;
    apply(p, s);

    XAUDIO2_BUFFER buffer{};
    buffer.Flags = looping ? 0u : XAUDIO2_END_OF_STREAM;
    buffer.AudioBytes = static_cast<UINT32>(format->data_bytes);
    buffer.pAudioData = s.wav.data() + format->data_offset;
    if (looping)
        buffer.LoopCount = XAUDIO2_LOOP_INFINITE;
    if (FAILED(voice->SubmitSourceBuffer(&buffer)) || FAILED(voice->Start(0u))) {
        voice->DestroyVoice();
        p.sounds.pop_back();
        return 0u;
    }
    return s.id;
}

} // namespace

std::uint32_t spatial_play(const void* owner, std::vector<std::uint8_t> wav, double x, double y, double z,
                           const Reach& reach) noexcept
{
    return start_voice(owner, std::move(wav), x, y, z, reach, false, 1.0f, 1.0f);
}

std::uint32_t spatial_play_loop(const void* owner, std::vector<std::uint8_t> wav, double x, double y, double z,
                                const Reach& reach, float gain_scale, float frequency_ratio) noexcept
{
    return start_voice(owner, std::move(wav), x, y, z, reach, true, gain_scale, frequency_ratio);
}

bool spatial_update_loop(const void* owner, std::uint32_t id, double x, double y, double z, float gain_scale,
                         float frequency_ratio) noexcept
{
    Locked locked;
    reap(locked.p);
    Sound* s = find_sound(locked.p, owner, id);
    if (s == nullptr || !s->looping)
        return false;
    if (std::isfinite(x) && std::isfinite(y) && std::isfinite(z)) {
        s->x = x;
        s->y = y;
        s->z = z;
    }
    s->gain_scale = sanitize_gain_scale(gain_scale);
    s->pitch = sanitize_pitch_ratio(frequency_ratio);
    apply(locked.p, *s);
    return true;
}

bool spatial_set_loop_gain(const void* owner, std::uint32_t id, float gain_scale) noexcept
{
    Locked locked;
    reap(locked.p);
    Sound* s = find_sound(locked.p, owner, id);
    if (s == nullptr || !s->looping)
        return false;
    s->gain_scale = sanitize_gain_scale(gain_scale);
    apply(locked.p, *s);
    return true;
}

bool spatial_move(const void* owner, std::uint32_t id, double x, double y, double z) noexcept
{
    Locked locked;
    reap(locked.p);
    Sound* s = find_sound(locked.p, owner, id);
    if (s == nullptr)
        return false;
    s->x = x;
    s->y = y;
    s->z = z;
    apply(locked.p, *s);
    return true;
}

bool spatial_stop(const void* owner, std::uint32_t id) noexcept
{
    Locked locked;
    Players& p = locked.p;
    reap(p);
    Sound* s = find_sound(p, owner, id);
    if (s == nullptr)
        return false;
    s->voice->DestroyVoice();
    p.sounds.erase(p.sounds.begin() + (s - p.sounds.data()));
    return true;
}

bool spatial_playing(const void* owner, std::uint32_t id) noexcept
{
    Locked locked;
    reap(locked.p);
    return find_sound(locked.p, owner, id) != nullptr;
}

void spatial_set_ears(const void* owner, const Ears& ears) noexcept
{
    Locked locked;
    Players& p = locked.p;
    bool known = false;
    for (auto& [who, heard] : p.ears) {
        if (who == owner) {
            heard = ears;
            known = true;
        }
    }
    if (!known) {
        try {
            p.ears.emplace_back(owner, ears);
        } catch (...) {
            return;
        }
    }
    reap(p);
    for (Sound& s : p.sounds) {
        if (s.owner == owner)
            apply(p, s);
    }
}

void spatial_stop_all(const void* owner) noexcept
{
    Locked locked;
    Players& p = locked.p;
    std::erase_if(p.sounds, [owner](Sound& s) {
        if (s.owner != owner)
            return false;
        s.voice->DestroyVoice();
        return true;
    });
    std::erase_if(p.ears, [owner](const auto& entry) { return entry.first == owner; });
}

void spatial_shutdown() noexcept
{
    Locked locked;
    Players& p = locked.p;
    close_players(p); // destroys the voices, unregisters the callbacks, releases the engine
    p.ears.clear();
    p.retry_after = 0;
}

#else

bool spatial_audio_available() noexcept
{
    return false;
}

bool spatial_has_room(std::size_t) noexcept
{
    return false;
}

void spatial_shutdown() noexcept {}

std::uint32_t spatial_play(const void*, std::vector<std::uint8_t>, double, double, double, const Reach&) noexcept
{
    return 0u;
}

std::uint32_t spatial_play_loop(const void*, std::vector<std::uint8_t>, double, double, double, const Reach&, float,
                                float) noexcept
{
    return 0u;
}

bool spatial_update_loop(const void*, std::uint32_t, double, double, double, float, float) noexcept
{
    return false;
}

bool spatial_set_loop_gain(const void*, std::uint32_t, float) noexcept
{
    return false;
}

bool spatial_move(const void*, std::uint32_t, double, double, double) noexcept
{
    return false;
}

bool spatial_stop(const void*, std::uint32_t) noexcept
{
    return false;
}

bool spatial_playing(const void*, std::uint32_t) noexcept
{
    return false;
}

void spatial_set_ears(const void*, const Ears&) noexcept {}

void spatial_stop_all(const void*) noexcept {}

#endif

} // namespace vise::luau
