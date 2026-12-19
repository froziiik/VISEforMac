#include <vise/anim_pose.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <thread>
#include <vector>

namespace {

using vise::AnimPoseManager;
using vise::BoneOverride;
using vise::ChannelRecord;
using vise::PoseBlend;
using vise::PoseMask;
using vise::PoseOverrideDesc;
using vise::PoseQuat;
using vise::PoseStatus;
using vise::PoseVec3;

#define CHECK(...)                                                                 \
    do {                                                                           \
        if (!(__VA_ARGS__)) {                                                      \
            std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #__VA_ARGS__); \
            return false;                                                          \
        }                                                                          \
    } while (false)

bool near(float a, float b)
{
    return std::fabs(a - b) <= 1.0e-4f;
}

bool quat_near(PoseQuat a, PoseQuat b)
{
    return near(a.x, b.x) && near(a.y, b.y) && near(a.z, b.z) && near(a.w, b.w);
}

PoseQuat y_rot(float half_radians)
{
    PoseQuat q;
    q.x = 0.0f;
    q.y = std::sin(half_radians);
    q.z = 0.0f;
    q.w = std::cos(half_radians);
    return q;
}

void write_identity(float* frame, std::size_t floats)
{
    for (std::size_t i = 0; i < floats; i += 4u) {
        frame[i] = 0.0f;
        frame[i + 1u] = 0.0f;
        frame[i + 2u] = 0.0f;
        frame[i + 3u] = 1.0f;
    }
}

PoseOverrideDesc desc_of(std::uint64_t ped, std::uint64_t owner, const BoneOverride* bones, std::size_t count)
{
    PoseOverrideDesc desc;
    desc.ped = ped;
    desc.owner = owner;
    desc.weight = 1.0f;
    desc.blend = PoseBlend::replace;
    desc.mask = PoseMask::full;
    desc.ttl_ms = 0;
    desc.bones = bones;
    desc.bone_count = count;
    return desc;
}

bool test_prologue_match_and_tamper()
{
    CHECK(vise::pose_fk_prologue_matches(vise::kPoseFkPrologue, vise::kPoseFkPrologueSize));
    std::uint8_t longer[20];
    std::memcpy(longer, vise::kPoseFkPrologue, vise::kPoseFkPrologueSize);
    longer[16] = 0x01u;
    longer[17] = 0x00u;
    longer[18] = 0x00u;
    longer[19] = 0x00u;
    CHECK(vise::pose_fk_prologue_matches(longer, sizeof(longer)));

    std::uint8_t tampered[16];
    std::memcpy(tampered, vise::kPoseFkPrologue, sizeof(tampered));
    tampered[15] = static_cast<std::uint8_t>(tampered[15] ^ 0x01u);
    CHECK(!vise::pose_fk_prologue_matches(tampered, sizeof(tampered)));
    tampered[15] = vise::kPoseFkPrologue[15];
    tampered[0] = 0x00u;
    CHECK(!vise::pose_fk_prologue_matches(tampered, sizeof(tampered)));
    CHECK(!vise::pose_fk_prologue_matches(vise::kPoseFkPrologue, vise::kPoseFkPrologueSize - 1u));
    CHECK(!vise::pose_fk_prologue_matches(nullptr, vise::kPoseFkPrologueSize));
    static_assert(vise::kPoseFkRva == 0x04DA5740u);
    return true;
}

bool test_quat_canonical_nlerp_slerp()
{
    const PoseQuat neg_identity{0.0f, 0.0f, 0.0f, -2.0f};
    const PoseQuat id = AnimPoseManager::canonicalize(neg_identity);
    CHECK(quat_near(id, PoseQuat{}));

    const PoseQuat unnormalized{0.0f, 2.0f, 0.0f, 0.0f};
    const PoseQuat unit = AnimPoseManager::canonicalize(unnormalized);
    CHECK(quat_near(unit, PoseQuat{0.0f, 1.0f, 0.0f, 0.0f}));

    const PoseQuat zero = AnimPoseManager::canonicalize(PoseQuat{0.0f, 0.0f, 0.0f, 0.0f});
    CHECK(quat_near(zero, PoseQuat{}));

    const float half_90 = 0.78539816339f;
    const PoseQuat q90 = y_rot(half_90);
    CHECK(quat_near(AnimPoseManager::nlerp(PoseQuat{}, q90, 0.0f), PoseQuat{}));
    CHECK(quat_near(AnimPoseManager::nlerp(PoseQuat{}, q90, 1.0f), AnimPoseManager::canonicalize(q90)));
    CHECK(quat_near(AnimPoseManager::slerp(PoseQuat{}, q90, 0.0f), PoseQuat{}));
    CHECK(quat_near(AnimPoseManager::slerp(PoseQuat{}, q90, 1.0f), AnimPoseManager::canonicalize(q90)));

    const PoseQuat q45 = y_rot(half_90 * 0.5f);
    CHECK(quat_near(AnimPoseManager::slerp(PoseQuat{}, q90, 0.5f), AnimPoseManager::canonicalize(q45)));

    const PoseQuat long_way{0.0f, 0.70710678118f, 0.0f, -0.70710678118f};
    const PoseQuat short_half = AnimPoseManager::slerp(PoseQuat{}, long_way, 0.5f);
    CHECK(near(short_half.y, -0.38268343236f));
    CHECK(near(short_half.w, 0.92387953251f));
    CHECK(quat_near(AnimPoseManager::nlerp(PoseQuat{}, PoseQuat{0.0f, 0.0f, 0.0f, -1.0f}, 0.5f), PoseQuat{}));
    return true;
}

bool test_snapshot_publish_keeps_old_view()
{
    AnimPoseManager poses;
    CHECK(poses.generation() == 0u);
    CHECK(poses.acquire().ped_count() == 0u);
    BoneOverride bone;
    bone.bone = 1u;
    bone.write_rotation = true;
    bone.rotation = PoseQuat{0.0f, 0.0f, 0.0f, 1.0f};
    const PoseOverrideDesc desc = desc_of(9u, 3u, &bone, 1u);
    CHECK(poses.set_override(desc) == PoseStatus::ok);
    const auto first = poses.acquire();
    CHECK(first.generation() == 1u);
    CHECK(first.ped_count() == 1u);
    CHECK(first.contains_ped(9u));
    CHECK(!poses.acquire().contains_ped(4u));

    BoneOverride other = bone;
    other.bone = 2u;
    const PoseOverrideDesc second = desc_of(4u, 3u, &other, 1u);
    CHECK(poses.set_override(second) == PoseStatus::ok);
    CHECK(poses.generation() == 2u);
    CHECK(first.generation() == 1u);
    CHECK(first.ped_count() == 1u);
    CHECK(!first.contains_ped(4u));
    CHECK(poses.acquire().contains_ped(4u));
    CHECK(poses.acquire().contains_ped(9u));

    CHECK(poses.set_override(desc) == PoseStatus::ok);
    CHECK(poses.acquire().ped_count() == 2u);
    CHECK(poses.generation() == 3u);
    return true;
}

bool test_concurrent_publish()
{
    AnimPoseManager poses;
    constexpr int kThreads = 4;
    constexpr int kEach = 32;
    std::vector<std::thread> threads;
    std::atomic<int> failures{0};
    threads.reserve(static_cast<std::size_t>(kThreads));
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&poses, &failures, t]() {
            for (int i = 0; i < kEach; ++i) {
                BoneOverride bone;
                bone.bone = 1u;
                bone.write_translation = true;
                bone.translation = PoseVec3{1.0f, 0.0f, 0.0f};
                PoseOverrideDesc desc = desc_of(static_cast<std::uint64_t>(t * kEach + i + 1),
                                                static_cast<std::uint64_t>(1000 + t), &bone, 1u);
                if (poses.set_override(desc) != PoseStatus::ok) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    CHECK(failures.load(std::memory_order_relaxed) == 0);
    const auto view = poses.acquire();
    CHECK(view.ped_count() == static_cast<std::size_t>(kThreads * kEach));
    CHECK(view.contains_ped(1u));
    CHECK(view.contains_ped(static_cast<std::uint64_t>(kThreads * kEach)));
    return true;
}

bool test_owner_cleanup_and_guards()
{
    AnimPoseManager poses;
    BoneOverride bone;
    bone.bone = 0u;
    bone.write_rotation = true;
    bone.rotation.w = 1.0f;
    CHECK(poses.set_override(desc_of(1u, 10u, &bone, 1u)) == PoseStatus::ok);
    CHECK(poses.set_override(desc_of(2u, 10u, &bone, 1u)) == PoseStatus::ok);
    CHECK(poses.set_override(desc_of(3u, 11u, &bone, 1u)) == PoseStatus::ok);
    CHECK(poses.clear_owner(10u) == 2u);
    CHECK(!poses.acquire().contains_ped(1u));
    CHECK(!poses.acquire().contains_ped(2u));
    CHECK(poses.acquire().contains_ped(3u));
    CHECK(poses.clear_owner(10u) == 0u);
    CHECK(poses.clear_ped(3u) == 1u);
    CHECK(poses.acquire().ped_count() == 0u);
    CHECK(poses.clear_ped(3u) == 0u);

    PoseOverrideDesc bad = desc_of(1u, 10u, &bone, 1u);
    bad.ped = 0u;
    CHECK(poses.set_override(bad) == PoseStatus::invalid_argument);
    bad = desc_of(1u, 10u, &bone, 1u);
    bad.owner = 0u;
    CHECK(poses.set_override(bad) == PoseStatus::invalid_argument);
    bad = desc_of(1u, 10u, &bone, 1u);
    bad.weight = 1.5f;
    CHECK(poses.set_override(bad) == PoseStatus::invalid_argument);
    bad.weight = -0.1f;
    CHECK(poses.set_override(bad) == PoseStatus::invalid_argument);
    bad = desc_of(1u, 10u, nullptr, 1u);
    CHECK(poses.set_override(bad) == PoseStatus::invalid_argument);
    bad = desc_of(1u, 10u, &bone, 0u);
    CHECK(poses.set_override(bad) == PoseStatus::invalid_argument);
    bone.write_rotation = false;
    bad = desc_of(1u, 10u, &bone, 1u);
    CHECK(poses.set_override(bad) == PoseStatus::invalid_argument);
    CHECK(poses.acquire().ped_count() == 0u);
    return true;
}

bool test_ttl_expiry()
{
    AnimPoseManager poses;
    const auto t0 = AnimPoseManager::Clock::time_point{};
    BoneOverride bone;
    bone.bone = 0u;
    bone.write_translation = true;
    bone.translation = PoseVec3{4.0f, 0.0f, 0.0f};
    PoseOverrideDesc desc = desc_of(5u, 8u, &bone, 1u);
    desc.ttl_ms = 10;
    CHECK(poses.set_override(desc, t0) == PoseStatus::ok);

    float frame[8] = {1.0f, 2.0f, 3.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    ChannelRecord record{};
    record.translation = 0u;
    record.rotation = 4u;
    const auto mid = t0 + std::chrono::milliseconds(5);
    CHECK(poses.apply_to_frame(frame, 8u, &record, 1u, 5u, mid));
    CHECK(near(frame[0], 4.0f));

    frame[0] = 1.0f;
    const auto late = t0 + std::chrono::milliseconds(10);
    CHECK(poses.apply_to_frame(frame, 8u, &record, 1u, 5u, late));
    CHECK(near(frame[0], 1.0f));
    CHECK(poses.acquire().contains_ped(5u));
    CHECK(poses.expire(late) == 1u);
    CHECK(!poses.acquire().contains_ped(5u));
    CHECK(poses.expire(late) == 0u);

    desc.ttl_ms = 0;
    CHECK(poses.set_override(desc, t0) == PoseStatus::ok);
    CHECK(poses.expire(late) == 0u);
    CHECK(poses.acquire().contains_ped(5u));
    desc.ttl_ms = -1;
    CHECK(poses.set_override(desc, t0) == PoseStatus::invalid_argument);
    return true;
}

bool test_apply_blend_mask_and_bounds()
{
    AnimPoseManager poses;
    const auto now = AnimPoseManager::Clock::time_point{};
    const PoseQuat q90 = y_rot(0.78539816339f);

    BoneOverride bone;
    bone.bone = 1u;
    bone.write_rotation = true;
    bone.write_translation = true;
    bone.rotation = q90;
    bone.translation = PoseVec3{0.0f, 2.0f, 0.0f};

    PoseOverrideDesc desc = desc_of(7u, 1u, &bone, 1u);
    desc.weight = 0.5f;
    desc.blend = PoseBlend::replace;
    CHECK(poses.set_override(desc, now) == PoseStatus::ok);

    float frame[16];
    write_identity(frame, 16u);
    frame[0] = 1.0f;
    frame[1] = 0.0f;
    frame[2] = 0.0f;
    frame[3] = 0.0f;
    frame[4] = 0.0f;
    frame[5] = 0.0f;
    frame[6] = 0.0f;
    frame[7] = 1.0f;

    ChannelRecord records[3] = {};
    records[1].translation = 0x8000u;
    records[1].rotation = 4u;

    CHECK(poses.apply_to_frame(frame, 16u, records, 3u, 7u, now));
    CHECK(near(frame[0], 0.5f));
    CHECK(near(frame[1], 1.0f));
    CHECK(near(frame[2], 0.0f));
    const PoseQuat expect = AnimPoseManager::slerp(PoseQuat{}, q90, 0.5f);
    CHECK(quat_near(PoseQuat{frame[4], frame[5], frame[6], frame[7]}, expect));

    desc.blend = PoseBlend::additive;
    desc.weight = 0.5f;
    bone.translation = PoseVec3{0.0f, 2.0f, 0.0f};
    desc = desc_of(7u, 1u, &bone, 1u);
    desc.blend = PoseBlend::additive;
    desc.weight = 0.5f;
    CHECK(poses.set_override(desc, now) == PoseStatus::ok);
    write_identity(frame, 16u);
    frame[0] = 1.0f;
    frame[1] = 0.0f;
    frame[2] = 0.0f;
    CHECK(poses.apply_to_frame(frame, 16u, records, 3u, 7u, now));
    CHECK(near(frame[0], 1.0f));
    CHECK(near(frame[1], 1.0f));
    CHECK(quat_near(PoseQuat{frame[4], frame[5], frame[6], frame[7]}, expect));

    BoneOverride masked[2] = {};
    masked[0].bone = 2u;
    masked[0].write_translation = true;
    masked[0].translation = PoseVec3{9.0f, 0.0f, 0.0f};
    masked[1].bone = 10u;
    masked[1].write_translation = true;
    masked[1].translation = PoseVec3{8.0f, 0.0f, 0.0f};
    PoseOverrideDesc upper = desc_of(7u, 1u, masked, 2u);
    upper.mask = PoseMask::upper_body;
    upper.weight = 1.0f;
    CHECK(poses.set_override(upper, now) == PoseStatus::ok);

    float wide[64];
    write_identity(wide, 64u);
    ChannelRecord wide_records[12] = {};
    for (std::uint16_t i = 0; i < 12u; ++i) {
        wide_records[i].translation = static_cast<std::uint16_t>(i * 4u);
        wide_records[i].rotation = static_cast<std::uint16_t>(i * 4u);
    }
    CHECK(poses.apply_to_frame(wide, 64u, wide_records, 12u, 7u, now));
    CHECK(near(wide[8], 0.0f));
    CHECK(near(wide[40], 8.0f));

    BoneOverride oob;
    oob.bone = 0u;
    oob.write_translation = true;
    oob.translation = PoseVec3{3.0f, 0.0f, 0.0f};
    PoseOverrideDesc oob_desc = desc_of(7u, 1u, &oob, 1u);
    CHECK(poses.set_override(oob_desc, now) == PoseStatus::ok);
    ChannelRecord oob_record{};
    oob_record.translation = 100u;
    oob_record.rotation = 4u;
    float untouched[16];
    write_identity(untouched, 16u);
    const float saved = untouched[0];
    CHECK(!poses.apply_to_frame(untouched, 16u, &oob_record, 1u, 7u, now));
    CHECK(near(untouched[0], saved));
    CHECK(!poses.apply_to_frame(nullptr, 16u, &oob_record, 1u, 7u, now));
    CHECK(!poses.apply_to_frame(untouched, 16u, nullptr, 3u, 7u, now));
    CHECK(!poses.apply_to_frame(untouched, 16u, records, 3u, 0u, now));
    CHECK(poses.apply_to_frame(nullptr, 0u, nullptr, 0u, 7u, now));
    CHECK(poses.apply_to_frame(untouched, 16u, records, 3u, 99u, now));
    CHECK(near(untouched[0], saved));
    return true;
}

void fill_sentinel(float* slot)
{
    const std::uint32_t bits[4] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
    std::memcpy(slot, bits, sizeof(bits));
}

bool slot_is_sentinel(const float* slot)
{
    std::uint32_t bits[4]{};
    std::memcpy(bits, slot, sizeof(bits));
    return bits[0] == 0xFFFFFFFFu && bits[1] == 0xFFFFFFFFu && bits[2] == 0xFFFFFFFFu &&
           bits[3] == 0xFFFFFFFFu;
}

bool test_apply_scale()
{
    AnimPoseManager poses;
    const auto now = AnimPoseManager::Clock::time_point{};

    BoneOverride bone;
    bone.bone = 0u;
    bone.write_scale = true;
    bone.scale = PoseVec3{1.5f, 2.0f, 0.5f};
    PoseOverrideDesc desc = desc_of(4u, 2u, &bone, 1u);
    CHECK(poses.set_override(desc, now) == PoseStatus::ok);

    float frame[16];
    write_identity(frame, 16u);
    frame[8] = 1.0f;
    frame[9] = 2.0f;
    frame[10] = 3.0f;
    frame[11] = 6.0f;
    ChannelRecord record{};
    record.translation = 0u;
    record.rotation = 4u;
    record.scale = 8u;
    CHECK(poses.apply_to_frame(frame, 16u, &record, 1u, 4u, now));
    CHECK(near(frame[8], 1.5f));
    CHECK(near(frame[9], 2.0f));
    CHECK(near(frame[10], 0.5f));
    CHECK(near(frame[11], 6.0f));
    CHECK(near(frame[0], 0.0f));
    CHECK(near(frame[3], 1.0f));
    CHECK(near(frame[7], 1.0f));

    bone.scale = PoseVec3{3.0f, 5.0f, 9.0f};
    desc = desc_of(4u, 2u, &bone, 1u);
    desc.weight = 0.5f;
    CHECK(poses.set_override(desc, now) == PoseStatus::ok);
    write_identity(frame, 16u);
    frame[8] = 1.0f;
    frame[9] = 1.0f;
    frame[10] = 1.0f;
    frame[11] = 0.125f;
    CHECK(poses.apply_to_frame(frame, 16u, &record, 1u, 4u, now));
    CHECK(near(frame[8], 2.0f));
    CHECK(near(frame[9], 3.0f));
    CHECK(near(frame[10], 5.0f));
    CHECK(near(frame[11], 0.125f));

    bone.scale = PoseVec3{1.0f, -2.0f, 0.5f};
    desc = desc_of(4u, 2u, &bone, 1u);
    desc.blend = PoseBlend::additive;
    desc.weight = 0.5f;
    CHECK(poses.set_override(desc, now) == PoseStatus::ok);
    write_identity(frame, 16u);
    frame[8] = 2.0f;
    frame[9] = 4.0f;
    frame[10] = 6.0f;
    frame[11] = -2.0f;
    CHECK(poses.apply_to_frame(frame, 16u, &record, 1u, 4u, now));
    CHECK(near(frame[8], 2.5f));
    CHECK(near(frame[9], 3.0f));
    CHECK(near(frame[10], 6.25f));
    CHECK(near(frame[11], -2.0f));

    bone.write_translation = true;
    bone.translation = PoseVec3{9.0f, 0.0f, 0.0f};
    bone.scale = PoseVec3{2.0f, 2.0f, 2.0f};
    desc = desc_of(4u, 2u, &bone, 1u);
    desc.weight = 1.0f;
    CHECK(poses.set_override(desc, now) == PoseStatus::ok);
    write_identity(frame, 16u);
    frame[0] = 1.0f;
    frame[1] = 1.0f;
    frame[2] = 1.0f;
    frame[3] = 3.0f;
    fill_sentinel(frame + 8);
    CHECK(poses.apply_to_frame(frame, 16u, &record, 1u, 4u, now, true));
    CHECK(near(frame[0], 9.0f));
    CHECK(near(frame[3], 3.0f));
    CHECK(slot_is_sentinel(frame + 8));

    bone.write_translation = false;
    bone.write_rotation = true;
    bone.rotation = y_rot(0.78539816339f);
    bone.write_scale = true;
    bone.scale = PoseVec3{4.0f, 0.0f, 0.0f};
    desc = desc_of(4u, 2u, &bone, 1u);
    CHECK(poses.set_override(desc, now) == PoseStatus::ok);
    write_identity(frame, 16u);
    const float saved_rot = frame[4];
    record.scale = 100u;
    CHECK(!poses.apply_to_frame(frame, 16u, &record, 1u, 4u, now));
    CHECK(near(frame[4], saved_rot));
    CHECK(near(frame[8], 0.0f));
    CHECK(near(frame[11], 1.0f));
    record.scale = 8u;

    const auto generation = poses.generation();
    bone.write_rotation = false;
    bone.scale = PoseVec3{std::numeric_limits<float>::quiet_NaN(), 1.0f, 1.0f};
    desc = desc_of(4u, 2u, &bone, 1u);
    CHECK(poses.set_override(desc, now) == PoseStatus::invalid_argument);
    bone.scale = PoseVec3{1.0f, std::numeric_limits<float>::infinity(), 1.0f};
    CHECK(poses.set_override(desc, now) == PoseStatus::invalid_argument);
    bone.scale = PoseVec3{1.0f, 1.0f, -std::numeric_limits<float>::infinity()};
    CHECK(poses.set_override(desc, now) == PoseStatus::invalid_argument);
    CHECK(poses.generation() == generation);

    const PoseQuat q90 = y_rot(0.78539816339f);
    bone.write_rotation = true;
    bone.write_translation = true;
    bone.write_scale = true;
    bone.rotation = q90;
    bone.translation = PoseVec3{2.0f, 0.0f, 0.0f};
    bone.scale = PoseVec3{2.0f, 3.0f, 4.0f};
    desc = desc_of(4u, 2u, &bone, 1u);
    desc.weight = 1.0f;
    desc.blend = PoseBlend::replace;
    CHECK(poses.set_override(desc, now) == PoseStatus::ok);
    write_identity(frame, 16u);
    frame[3] = 9.0f;
    frame[11] = 4.0f;
    CHECK(poses.apply_to_frame(frame, 16u, &record, 1u, 4u, now));
    CHECK(near(frame[0], 2.0f));
    CHECK(near(frame[3], 9.0f));
    CHECK(quat_near(PoseQuat{frame[4], frame[5], frame[6], frame[7]}, AnimPoseManager::canonicalize(q90)));
    CHECK(near(frame[8], 2.0f));
    CHECK(near(frame[9], 3.0f));
    CHECK(near(frame[10], 4.0f));
    CHECK(near(frame[11], 4.0f));

    BoneOverride masked[2] = {};
    masked[0].bone = 2u;
    masked[0].write_scale = true;
    masked[0].scale = PoseVec3{9.0f, 9.0f, 9.0f};
    masked[1].bone = 10u;
    masked[1].write_scale = true;
    masked[1].scale = PoseVec3{8.0f, 1.0f, 0.5f};
    PoseOverrideDesc upper = desc_of(4u, 2u, masked, 2u);
    upper.mask = PoseMask::upper_body;
    CHECK(poses.set_override(upper, now) == PoseStatus::ok);
    float wide[64];
    write_identity(wide, 64u);
    wide[11] = 0.25f;
    wide[43] = 0.75f;
    ChannelRecord wide_records[12] = {};
    for (std::uint16_t i = 0; i < 12u; ++i) {
        wide_records[i].translation = static_cast<std::uint16_t>(i * 4u);
        wide_records[i].rotation = static_cast<std::uint16_t>(i * 4u);
        wide_records[i].scale = static_cast<std::uint16_t>(i * 4u);
    }
    CHECK(poses.apply_to_frame(wide, 64u, wide_records, 12u, 4u, now));
    CHECK(near(wide[8], 0.0f));
    CHECK(near(wide[9], 0.0f));
    CHECK(near(wide[10], 0.0f));
    CHECK(near(wide[11], 0.25f));
    CHECK(near(wide[40], 8.0f));
    CHECK(near(wide[41], 1.0f));
    CHECK(near(wide[42], 0.5f));
    CHECK(near(wide[43], 0.75f));
    return true;
}

bool test_frame_span_ignores_wild_channel_index()
{
    CHECK(vise::pose_fk_frame_span(nullptr, 1u, 64u) == 0u);
    CHECK(vise::pose_fk_frame_span(nullptr, 0u, 64u) == 0u);

    ChannelRecord packed{};
    packed.translation = 0u;
    packed.rotation = 4u;
    packed.scale = 8u;
    CHECK(vise::pose_fk_frame_span(&packed, 1u, 64u) == 12u);
    CHECK(vise::pose_fk_frame_span(&packed, 1u, 3u) == 0u);

    ChannelRecord shared = packed;
    shared.translation = static_cast<std::uint16_t>(0x8000u);
    shared.rotation = static_cast<std::uint16_t>(0x8000u | 4u);
    shared.scale = static_cast<std::uint16_t>(0x8000u | 8u);
    CHECK(vise::pose_fk_frame_span(&shared, 1u, 64u) == 0u);

    // Low 15 bits of 0x7FFF sit far past one bone's 16-float budget. That index
    // must not become the writable span, even when the pages beyond it are mapped.
    ChannelRecord wild{};
    wild.rotation = static_cast<std::uint16_t>(0x7FFFu);
    wild.translation = static_cast<std::uint16_t>(0x8000u);
    wild.scale = static_cast<std::uint16_t>(0x8000u);
    CHECK(vise::pose_fk_frame_span(&wild, 1u, vise::kPoseMaxFrameFloats) == 0u);

    ChannelRecord mixed = wild;
    mixed.translation = 0u;
    CHECK(vise::pose_fk_frame_span(&mixed, 1u, 64u) == 4u);
    return true;
}

} // namespace

int main()
{
    struct Test {
        const char* name;
        bool (*fn)();
    };
    const Test tests[] = {
        {"prologue_match_and_tamper", test_prologue_match_and_tamper},
        {"quat_canonical_nlerp_slerp", test_quat_canonical_nlerp_slerp},
        {"snapshot_publish_keeps_old_view", test_snapshot_publish_keeps_old_view},
        {"concurrent_publish", test_concurrent_publish},
        {"owner_cleanup_and_guards", test_owner_cleanup_and_guards},
        {"ttl_expiry", test_ttl_expiry},
        {"apply_blend_mask_and_bounds", test_apply_blend_mask_and_bounds},
        {"apply_scale", test_apply_scale},
        {"frame_span_ignores_wild_channel_index", test_frame_span_ignores_wild_channel_index},
    };
    int failed = 0;
    for (const Test& test : tests) {
        const bool ok = test.fn();
        std::printf("%s: %s\n", test.name, ok ? "ok" : "FAILED");
        if (!ok) {
            ++failed;
        }
    }
    return failed == 0 ? 0 : 1;
}
