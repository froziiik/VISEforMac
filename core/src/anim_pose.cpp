#include <vise/anim_pose.hpp>
#include <vise/atomic_shared_ptr.hpp>

#include <atomic>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

namespace vise {
namespace {

constexpr std::size_t kMaxBonesPerOverride = 4096u;
constexpr std::size_t kMaxOverrides = 4096u;
constexpr std::int64_t kMaxTtlMs = 86400000LL * 365LL;
constexpr float kSlerpNlerpDot = 0.9995f;

float clampf(float v, float lo, float hi) noexcept
{
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

bool weight_ok(float w) noexcept
{
    return w >= 0.0f && w <= 1.0f;
}

float dot4(PoseQuat a, PoseQuat b) noexcept
{
    return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
}

PoseQuat mul_quat(PoseQuat a, PoseQuat b) noexcept
{
    PoseQuat o;
    o.x = a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y;
    o.y = a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x;
    o.z = a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w;
    o.w = a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z;
    return o;
}

struct BoneWrite {
    std::uint32_t bone = 0;
    bool write_rotation = false;
    bool write_translation = false;
    bool write_scale = false;
    PoseQuat rotation{};
    PoseVec3 translation{};
    PoseVec3 scale{1.0f, 1.0f, 1.0f};
};

struct PedPose {
    std::uint64_t ped = 0;
    std::uint64_t owner = 0;
    float weight = 1.0f;
    PoseBlend blend = PoseBlend::replace;
    PoseMask mask = PoseMask::full;
    bool persistent = true;
    AnimPoseManager::Clock::time_point deadline{};
    std::vector<BoneWrite> bones;
};

bool alive(const PedPose& pose, AnimPoseManager::Clock::time_point now) noexcept
{
    return pose.persistent || pose.deadline > now;
}

bool bone_allowed(const PedPose& pose, std::uint32_t bone) noexcept
{
    if (pose.mask == PoseMask::upper_body) {
        return pose_bone_in_upper_body(bone);
    }
    return pose.mask == PoseMask::full;
}

std::uint32_t channel_index(std::uint16_t raw) noexcept
{
    return static_cast<std::uint32_t>(raw & 0x7FFFu);
}

bool channel_is_sentinel(const float* frame, std::uint32_t index) noexcept
{
    std::uint32_t bits[4]{};
    std::memcpy(bits, frame + index, sizeof(bits));
    return bits[0] == 0xFFFFFFFFu && bits[1] == 0xFFFFFFFFu && bits[2] == 0xFFFFFFFFu &&
           bits[3] == 0xFFFFFFFFu;
}

bool float4_in_range(std::uint32_t index, std::size_t frame_floats) noexcept
{
    return static_cast<std::size_t>(index) + 4u <= frame_floats;
}

PoseStatus validate(const PoseOverrideDesc& desc) noexcept
{
    if (desc.ped == 0u || desc.owner == 0u) {
        return PoseStatus::invalid_argument;
    }
    if (!weight_ok(desc.weight)) {
        return PoseStatus::invalid_argument;
    }
    if (desc.blend != PoseBlend::replace && desc.blend != PoseBlend::additive) {
        return PoseStatus::invalid_argument;
    }
    if (desc.mask != PoseMask::full && desc.mask != PoseMask::upper_body) {
        return PoseStatus::invalid_argument;
    }
    if (desc.ttl_ms < 0 || desc.ttl_ms > kMaxTtlMs) {
        return PoseStatus::invalid_argument;
    }
    if (desc.bones == nullptr || desc.bone_count == 0u || desc.bone_count > kMaxBonesPerOverride) {
        return PoseStatus::invalid_argument;
    }
    for (std::size_t i = 0; i < desc.bone_count; ++i) {
        const BoneOverride& bone = desc.bones[i];
        if (!bone.write_rotation && !bone.write_translation && !bone.write_scale) {
            return PoseStatus::invalid_argument;
        }
        if (bone.write_scale &&
            (!std::isfinite(bone.scale.x) || !std::isfinite(bone.scale.y) || !std::isfinite(bone.scale.z))) {
            return PoseStatus::invalid_argument;
        }
    }
    return PoseStatus::ok;
}

void read_quat(const float* frame, std::uint32_t index, PoseQuat& out) noexcept
{
    const float* p = frame + index;
    out.x = p[0];
    out.y = p[1];
    out.z = p[2];
    out.w = p[3];
}

void write_quat(float* frame, std::uint32_t index, PoseQuat q) noexcept
{
    float* p = frame + index;
    p[0] = q.x;
    p[1] = q.y;
    p[2] = q.z;
    p[3] = q.w;
}

void blend_rotation(float* frame, std::uint32_t index, PoseQuat override_q, PoseBlend blend, float weight) noexcept
{
    PoseQuat current{};
    read_quat(frame, index, current);
    PoseQuat written{};
    if (blend == PoseBlend::additive) {
        const PoseQuat delta = AnimPoseManager::slerp(PoseQuat{}, override_q, weight);
        written = AnimPoseManager::canonicalize(mul_quat(current, delta));
    } else {
        written = AnimPoseManager::slerp(current, override_q, weight);
    }
    write_quat(frame, index, written);
}

void blend_translation(float* frame, std::uint32_t index, PoseVec3 override_p, PoseBlend blend,
                       float weight) noexcept
{
    float* p = frame + index;
    if (blend == PoseBlend::additive) {
        p[0] += override_p.x * weight;
        p[1] += override_p.y * weight;
        p[2] += override_p.z * weight;
    } else {
        p[0] += (override_p.x - p[0]) * weight;
        p[1] += (override_p.y - p[1]) * weight;
        p[2] += (override_p.z - p[2]) * weight;
    }
}

// XYZ only. FK stores the scale float4 intact, so lane w stays whatever the clip wrote.
void blend_scale(float* frame, std::uint32_t index, PoseVec3 override_s, PoseBlend blend,
                 float weight) noexcept
{
    float* s = frame + index;
    if (blend == PoseBlend::additive) {
        s[0] += override_s.x * weight;
        s[1] += override_s.y * weight;
        s[2] += override_s.z * weight;
    } else {
        s[0] += (override_s.x - s[0]) * weight;
        s[1] += (override_s.y - s[1]) * weight;
        s[2] += (override_s.z - s[2]) * weight;
    }
}

} // namespace

struct PoseSnapshot::Core {
    std::uint64_t generation = 0;
    std::vector<PedPose> peds;
};

std::uint64_t PoseSnapshot::generation() const noexcept
{
    return core_ ? core_->generation : 0u;
}

std::size_t PoseSnapshot::ped_count() const noexcept
{
    return core_ ? core_->peds.size() : 0u;
}

bool PoseSnapshot::contains_ped(std::uint64_t ped) const noexcept
{
    if (!core_) {
        return false;
    }
    for (const PedPose& pose : core_->peds) {
        if (pose.ped == ped) {
            return true;
        }
    }
    return false;
}

struct AnimPoseManager::State {
    AtomicSharedPtr<const PoseSnapshot::Core> published;
};

AnimPoseManager::AnimPoseManager() : state_(std::make_unique<State>()) {}

AnimPoseManager::~AnimPoseManager() = default;

template <typename Edit>
bool AnimPoseManager::commit_edit(Edit&& edit)
{
    std::shared_ptr<const PoseSnapshot::Core> cur = state_->published.load(std::memory_order_acquire);
    for (;;) {
        auto next = std::make_shared<PoseSnapshot::Core>();
        if (cur) {
            next->peds = cur->peds;
            next->generation = cur->generation;
        }
        if (!edit(*next)) {
            return false;
        }
        next->generation += 1u;
        std::shared_ptr<const PoseSnapshot::Core> published = next;
        if (state_->published.compare_exchange_weak(cur, published, std::memory_order_acq_rel,
                                                    std::memory_order_acquire)) {
            return true;
        }
    }
}

PoseStatus AnimPoseManager::set_override(const PoseOverrideDesc& desc)
{
    return set_override(desc, Clock::now());
}

PoseStatus AnimPoseManager::set_override(const PoseOverrideDesc& desc, Clock::time_point now)
{
    const PoseStatus status = validate(desc);
    if (status != PoseStatus::ok) {
        return status;
    }

    PedPose incoming;
    incoming.ped = desc.ped;
    incoming.owner = desc.owner;
    incoming.weight = desc.weight;
    incoming.blend = desc.blend;
    incoming.mask = desc.mask;
    incoming.persistent = desc.ttl_ms == 0;
    if (!incoming.persistent) {
        incoming.deadline = now + std::chrono::milliseconds(desc.ttl_ms);
    }
    incoming.bones.reserve(desc.bone_count);
    for (std::size_t i = 0; i < desc.bone_count; ++i) {
        const BoneOverride& src = desc.bones[i];
        BoneWrite bone;
        bone.bone = src.bone;
        bone.write_rotation = src.write_rotation;
        bone.write_translation = src.write_translation;
        bone.write_scale = src.write_scale;
        bone.rotation = src.write_rotation ? canonicalize(src.rotation) : PoseQuat{};
        bone.translation = src.translation;
        bone.scale = src.scale;
        incoming.bones.push_back(bone);
    }

    const bool published = commit_edit([&](PoseSnapshot::Core& core) {
        PedPose entry = incoming;
        for (PedPose& pose : core.peds) {
            if (pose.ped == entry.ped && pose.owner == entry.owner) {
                pose = std::move(entry);
                return true;
            }
        }
        if (core.peds.size() >= kMaxOverrides) {
            return false;
        }
        core.peds.push_back(std::move(entry));
        return true;
    });
    return published ? PoseStatus::ok : PoseStatus::invalid_argument;
}

std::size_t AnimPoseManager::clear_ped(std::uint64_t ped)
{
    std::size_t removed = 0;
    commit_edit([&](PoseSnapshot::Core& core) {
        std::size_t write = 0;
        for (std::size_t i = 0; i < core.peds.size(); ++i) {
            if (core.peds[i].ped == ped) {
                continue;
            }
            if (write != i) {
                core.peds[write] = std::move(core.peds[i]);
            }
            ++write;
        }
        removed = core.peds.size() - write;
        if (removed == 0u) {
            return false;
        }
        core.peds.resize(write);
        return true;
    });
    return removed;
}

std::size_t AnimPoseManager::clear_owner(std::uint64_t owner)
{
    std::size_t removed = 0;
    commit_edit([&](PoseSnapshot::Core& core) {
        std::size_t write = 0;
        for (std::size_t i = 0; i < core.peds.size(); ++i) {
            if (core.peds[i].owner == owner) {
                continue;
            }
            if (write != i) {
                core.peds[write] = std::move(core.peds[i]);
            }
            ++write;
        }
        removed = core.peds.size() - write;
        if (removed == 0u) {
            return false;
        }
        core.peds.resize(write);
        return true;
    });
    return removed;
}

std::size_t AnimPoseManager::expire(Clock::time_point now)
{
    std::size_t removed = 0;
    commit_edit([&](PoseSnapshot::Core& core) {
        std::size_t write = 0;
        for (std::size_t i = 0; i < core.peds.size(); ++i) {
            if (!alive(core.peds[i], now)) {
                continue;
            }
            if (write != i) {
                core.peds[write] = std::move(core.peds[i]);
            }
            ++write;
        }
        removed = core.peds.size() - write;
        if (removed == 0u) {
            return false;
        }
        core.peds.resize(write);
        return true;
    });
    return removed;
}

PoseSnapshot AnimPoseManager::acquire() const
{
    PoseSnapshot view;
    view.core_ = state_->published.load(std::memory_order_acquire);
    return view;
}

std::uint64_t AnimPoseManager::generation() const noexcept
{
    const std::shared_ptr<const PoseSnapshot::Core> core = state_->published.load(std::memory_order_acquire);
    return core ? core->generation : 0u;
}

bool AnimPoseManager::apply_to_frame(float* frame, std::size_t frame_floats, const ChannelRecord* records,
                                     std::size_t count, std::uint64_t ped,
                                     bool skip_shared_standin) const noexcept
{
    return apply_to_frame(frame, frame_floats, records, count, ped, Clock::now(), skip_shared_standin);
}

bool AnimPoseManager::apply_to_frame(float* frame, std::size_t frame_floats, const ChannelRecord* records,
                                     std::size_t count, std::uint64_t ped, Clock::time_point now,
                                     bool skip_shared_standin) const noexcept
{
    if (ped == 0u) {
        return false;
    }
    if (count > 0u && (frame == nullptr || records == nullptr)) {
        return false;
    }
    if (frame == nullptr) {
        return count == 0u && frame_floats == 0u;
    }
    if (records == nullptr && count != 0u) {
        return false;
    }

    const std::shared_ptr<const PoseSnapshot::Core> core = state_->published.load(std::memory_order_acquire);
    if (!core) {
        return true;
    }

    for (const PedPose& pose : core->peds) {
        if (pose.ped != ped || !alive(pose, now)) {
            continue;
        }
        for (const BoneWrite& bone : pose.bones) {
            if (!bone_allowed(pose, bone.bone) || bone.bone >= count) {
                continue;
            }
            const ChannelRecord& record = records[bone.bone];
            if (bone.write_rotation && (!skip_shared_standin || (record.rotation & 0x8000u) == 0u) &&
                !float4_in_range(channel_index(record.rotation), frame_floats)) {
                return false;
            }
            if (bone.write_translation && (!skip_shared_standin || (record.translation & 0x8000u) == 0u) &&
                !float4_in_range(channel_index(record.translation), frame_floats)) {
                return false;
            }
            if (bone.write_scale && (!skip_shared_standin || (record.scale & 0x8000u) == 0u) &&
                !float4_in_range(channel_index(record.scale), frame_floats)) {
                return false;
            }
        }
    }

    for (const PedPose& pose : core->peds) {
        if (pose.ped != ped || !alive(pose, now)) {
            continue;
        }
        for (const BoneWrite& bone : pose.bones) {
            if (!bone_allowed(pose, bone.bone) || bone.bone >= count) {
                continue;
            }
            const ChannelRecord& record = records[bone.bone];
            if (bone.write_rotation && (!skip_shared_standin || (record.rotation & 0x8000u) == 0u)) {
                const std::uint32_t idx = channel_index(record.rotation);
                if (!skip_shared_standin || !channel_is_sentinel(frame, idx)) {
                    blend_rotation(frame, idx, bone.rotation, pose.blend, pose.weight);
                }
            }
            if (bone.write_translation && (!skip_shared_standin || (record.translation & 0x8000u) == 0u)) {
                const std::uint32_t idx = channel_index(record.translation);
                if (!skip_shared_standin || !channel_is_sentinel(frame, idx)) {
                    blend_translation(frame, idx, bone.translation, pose.blend, pose.weight);
                }
            }
            if (bone.write_scale && (!skip_shared_standin || (record.scale & 0x8000u) == 0u)) {
                const std::uint32_t idx = channel_index(record.scale);
                if (!skip_shared_standin || !channel_is_sentinel(frame, idx)) {
                    blend_scale(frame, idx, bone.scale, pose.blend, pose.weight);
                }
            }
        }
    }
    return true;
}

PoseQuat AnimPoseManager::canonicalize(PoseQuat q) noexcept
{
    const float len_sq = dot4(q, q);
    if (!(len_sq > 0.0f)) {
        return PoseQuat{};
    }
    const float inv = 1.0f / std::sqrt(len_sq);
    q.x *= inv;
    q.y *= inv;
    q.z *= inv;
    q.w *= inv;
    if (q.w < 0.0f) {
        q.x = -q.x;
        q.y = -q.y;
        q.z = -q.z;
        q.w = -q.w;
    }
    return q;
}

PoseQuat AnimPoseManager::nlerp(PoseQuat a, PoseQuat b, float t) noexcept
{
    a = canonicalize(a);
    b = canonicalize(b);
    if (dot4(a, b) < 0.0f) {
        b.x = -b.x;
        b.y = -b.y;
        b.z = -b.z;
        b.w = -b.w;
    }
    t = clampf(t, 0.0f, 1.0f);
    PoseQuat r;
    r.x = a.x + (b.x - a.x) * t;
    r.y = a.y + (b.y - a.y) * t;
    r.z = a.z + (b.z - a.z) * t;
    r.w = a.w + (b.w - a.w) * t;
    return canonicalize(r);
}

PoseQuat AnimPoseManager::slerp(PoseQuat a, PoseQuat b, float t) noexcept
{
    a = canonicalize(a);
    b = canonicalize(b);
    float d = dot4(a, b);
    if (d < 0.0f) {
        b.x = -b.x;
        b.y = -b.y;
        b.z = -b.z;
        b.w = -b.w;
        d = -d;
    }
    t = clampf(t, 0.0f, 1.0f);
    if (d > kSlerpNlerpDot) {
        return nlerp(a, b, t);
    }
    const float theta = std::acos(clampf(d, -1.0f, 1.0f));
    const float s = std::sin(theta);
    if (!(s > 0.0f)) {
        return nlerp(a, b, t);
    }
    const float w0 = std::sin((1.0f - t) * theta) / s;
    const float w1 = std::sin(t * theta) / s;
    PoseQuat r;
    r.x = a.x * w0 + b.x * w1;
    r.y = a.y * w0 + b.y * w1;
    r.z = a.z * w0 + b.z * w1;
    r.w = a.w * w0 + b.w * w1;
    return canonicalize(r);
}

bool pose_fk_prologue_matches(const std::uint8_t* bytes, std::size_t size) noexcept
{
    if (bytes == nullptr || size < kPoseFkPrologueSize) {
        return false;
    }
    return std::memcmp(bytes, kPoseFkPrologue, kPoseFkPrologueSize) == 0;
}

} // namespace vise
