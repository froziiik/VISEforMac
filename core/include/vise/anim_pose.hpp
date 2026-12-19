#pragma once

// Pose FK override core for the unified skeletal pass at RVA 0x04DA5740
// (GTA VI 1.0.2.1). Script ticks publish an immutable snapshot. The FK thread
// only reads that snapshot and writes frame channels. It never takes a lock
// and never writes the pose-state block the game fills with vmovntps.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace vise {

inline constexpr std::uint32_t kPoseFkRva = 0x04DA5740u;
inline constexpr std::size_t kPoseFkPrologueSize = 16u;
// push r15/r14/r13/r12/rsi/rdi/rbp/rbx; sub rsp, 0x128 (first 16 bytes).
inline constexpr std::uint8_t kPoseFkPrologue[kPoseFkPrologueSize] = {
    0x41u, 0x57u, 0x41u, 0x56u, 0x41u, 0x55u, 0x41u, 0x54u,
    0x56u, 0x57u, 0x55u, 0x53u, 0x48u, 0x81u, 0xECu, 0x28u,
};

// True when the first 16 bytes match kPoseFkPrologue. A null pointer, a short
// span, or any differing byte is a mismatch (the hook must not install).
bool pose_fk_prologue_matches(const std::uint8_t* bytes, std::size_t size) noexcept;

// xyzw. Canonical form is unit length with w >= 0 (q and -q are the same rotation).
struct PoseQuat {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;
};

struct PoseVec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

enum class PoseBlend : std::uint8_t { replace = 0, additive = 1 };

// full: every listed bone. upper_body: VISE humanoid preset, bone indices
// [8, 32). Root and legs (0..7) stay on the clip.
enum class PoseMask : std::uint8_t { full = 0, upper_body = 1 };

inline constexpr std::uint32_t kUpperBodyBoneBegin = 8u;
inline constexpr std::uint32_t kUpperBodyBoneEnd = 32u;

inline constexpr bool pose_bone_in_upper_body(std::uint32_t bone) noexcept
{
    return bone >= kUpperBodyBoneBegin && bone < kUpperBodyBoneEnd;
}

// 12-byte channel record consumed by 0x04DA5A80. The float index is the low
// 15 bits; bit 15 is ignored by the game. Bone identity is the record's index
// in the packed array (the FK's running bone counter), not a field in here.
struct ChannelRecord {
    std::uint16_t translation = 0;
    std::uint16_t rotation = 0;
    std::uint16_t scale = 0;
    std::uint16_t unused0 = 0;
    std::uint32_t unused1 = 0;
};

static_assert(sizeof(ChannelRecord) == 12u, "channel record is 12 bytes");

// A packed bone owns three float4 channels. 16 floats leaves room for one
// unused channel without letting a corrupt index define the write window.
inline constexpr std::size_t kPoseFloatsPerBone = 16u;
inline constexpr std::size_t kPoseMaxFrameFloats = 65536u;

inline constexpr std::uint32_t pose_channel_float_index(std::uint16_t packed) noexcept
{
    return static_cast<std::uint32_t>(packed & 0x7FFFu);
}

inline constexpr bool pose_channel_is_shared(std::uint16_t packed) noexcept
{
    return (packed & 0x8000u) != 0u;
}

// Floats an FK apply may write. `readable_floats` is the caller's independent
// bound (how much of `frame` is actually mapped). A channel index does not
// grow that bound: indices past the structural budget or past the readable
// run are ignored, so a cutscene or non-human record cannot aim a write at
// 65536 floats of neighbouring memory.
inline std::size_t pose_fk_frame_span(const ChannelRecord* records,
                                     std::size_t bone_count,
                                     std::size_t readable_floats) noexcept
{
    if (records == nullptr || bone_count == 0u || readable_floats < 4u)
        return 0u;
    if (bone_count > kPoseMaxFrameFloats / kPoseFloatsPerBone)
        bone_count = kPoseMaxFrameFloats / kPoseFloatsPerBone;
    const std::size_t budget = bone_count * kPoseFloatsPerBone;
    std::size_t limit = readable_floats < budget ? readable_floats : budget;
    if (limit > kPoseMaxFrameFloats)
        limit = kPoseMaxFrameFloats;
    std::size_t span = 0u;
    for (std::size_t i = 0u; i < bone_count; ++i) {
        const ChannelRecord& rec = records[i];
        const std::uint16_t packed[3] = {rec.translation, rec.rotation, rec.scale};
        for (const std::uint16_t channel : packed) {
            if (pose_channel_is_shared(channel))
                continue;
            const std::size_t end = static_cast<std::size_t>(pose_channel_float_index(channel)) + 4u;
            if (end <= limit && end > span)
                span = end;
        }
    }
    return span;
}

enum class PoseStatus : std::uint8_t { ok = 0, invalid_argument = 1 };

struct BoneOverride {
    std::uint32_t bone = 0;
    bool write_rotation = false;
    bool write_translation = false;
    bool write_scale = false;
    PoseQuat rotation{};
    PoseVec3 translation{};
    PoseVec3 scale{1.0f, 1.0f, 1.0f};
};

// ttl_ms == 0 keeps the override until clear_ped / clear_owner. A positive
// value expires at `now + ttl_ms` on the steady clock the caller passes in.
struct PoseOverrideDesc {
    std::uint64_t ped = 0;
    std::uint64_t owner = 0;
    float weight = 1.0f;
    PoseBlend blend = PoseBlend::replace;
    PoseMask mask = PoseMask::full;
    std::int64_t ttl_ms = 0;
    const BoneOverride* bones = nullptr;
    std::size_t bone_count = 0;
};

// Immutable published view. Copies stay valid after later publishes.
class PoseSnapshot {
public:
    PoseSnapshot() noexcept = default;

    [[nodiscard]] std::uint64_t generation() const noexcept;
    [[nodiscard]] std::size_t ped_count() const noexcept;
    [[nodiscard]] bool contains_ped(std::uint64_t ped) const noexcept;

private:
    struct Core;
    friend class AnimPoseManager;
    std::shared_ptr<const Core> core_{};
};

// Publishers CAS a new shared snapshot into place. Readers copy the
// shared_ptr (acquire) and apply it with no lock. The previous snapshot
// stays alive until the last reader drops it.
class AnimPoseManager {
public:
    using Clock = std::chrono::steady_clock;

    AnimPoseManager();
    ~AnimPoseManager();

    AnimPoseManager(const AnimPoseManager&) = delete;
    AnimPoseManager& operator=(const AnimPoseManager&) = delete;

    PoseStatus set_override(const PoseOverrideDesc& desc);
    PoseStatus set_override(const PoseOverrideDesc& desc, Clock::time_point now);

    // Drops every override on this ped, any owner. Returns how many entries
    // were removed.
    std::size_t clear_ped(std::uint64_t ped);

    // Drops every entry with this owner tag. One linear pass over the entries.
    std::size_t clear_owner(std::uint64_t owner);

    // Drops entries whose deadline is <= now. Persistent entries stay.
    std::size_t expire(Clock::time_point now);

    [[nodiscard]] PoseSnapshot acquire() const;
    [[nodiscard]] std::uint64_t generation() const noexcept;

    // Writes rotation (xyzw), translation (xyz, w left alone), and scale
    // (xyz, w left alone) into `frame`.
    // `frame_floats` is the length of `frame`. Channel indices are masked with
    // 0x7FFF and rejected when the float4 would run past the buffer. A null
    // frame or record pointer with a non-zero count fails and writes nothing.
    // Returns false on a bad argument or an out-of-range channel; the frame
    // is left unchanged in that case. Missing peds and expired entries are
    // not errors.
    bool apply_to_frame(float* frame, std::size_t frame_floats, const ChannelRecord* records,
                        std::size_t count, std::uint64_t ped, Clock::time_point now,
                        bool skip_shared_standin = false) const noexcept;

    bool apply_to_frame(float* frame, std::size_t frame_floats, const ChannelRecord* records,
                        std::size_t count, std::uint64_t ped,
                        bool skip_shared_standin = false) const noexcept;

    static PoseQuat canonicalize(PoseQuat q) noexcept;
    static PoseQuat nlerp(PoseQuat a, PoseQuat b, float t) noexcept;
    static PoseQuat slerp(PoseQuat a, PoseQuat b, float t) noexcept;

private:
    struct State;
    template <typename Edit>
    bool commit_edit(Edit&& edit);

    std::unique_ptr<State> state_;
};

} // namespace vise
