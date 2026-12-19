#include <vise/shop_catalog.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void check_impl(bool cond, const char* expr, int line)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check_impl(static_cast<bool>(expr), #expr, __LINE__)

struct FakeCollectionSlot {
    alignas(8) std::array<uint8_t, vise::core::kItemDbCollectionSlotStride> raw{};

    void init(uint32_t* hashes, uint16_t count, uint16_t capacity, int32_t slot_id, uint8_t active)
    {
        raw.fill(0x5Au);
        std::memcpy(raw.data() + vise::core::kItemDbCollectionSlotHashesOffset, &hashes, sizeof(hashes));
        std::memcpy(raw.data() + vise::core::kItemDbCollectionSlotCountOffset, &count, sizeof(count));
        std::memcpy(raw.data() + vise::core::kItemDbCollectionSlotCapacityOffset, &capacity, sizeof(capacity));
        std::memcpy(raw.data() + vise::core::kItemDbCollectionSlotIdOffset, &slot_id, sizeof(slot_id));
        std::memcpy(raw.data() + vise::core::kItemDbCollectionSlotActiveOffset, &active, sizeof(active));
    }

    uint32_t* hashes() const
    {
        uint32_t* ptr = nullptr;
        std::memcpy(&ptr, raw.data() + vise::core::kItemDbCollectionSlotHashesOffset, sizeof(ptr));
        return ptr;
    }

    uint16_t count() const
    {
        uint16_t value = 0u;
        std::memcpy(&value, raw.data() + vise::core::kItemDbCollectionSlotCountOffset, sizeof(value));
        return value;
    }

    uint16_t capacity() const
    {
        uint16_t value = 0u;
        std::memcpy(&value, raw.data() + vise::core::kItemDbCollectionSlotCapacityOffset, sizeof(value));
        return value;
    }

    int32_t slot_id() const
    {
        int32_t value = -1;
        std::memcpy(&value, raw.data() + vise::core::kItemDbCollectionSlotIdOffset, sizeof(value));
        return value;
    }

    uint8_t active() const
    {
        return raw[vise::core::kItemDbCollectionSlotActiveOffset];
    }
};

static_assert(sizeof(FakeCollectionSlot) == vise::core::kItemDbCollectionSlotStride);

// ---------------------------------------------------------------------------
// 1. Prologue verification & tamper rejection
// ---------------------------------------------------------------------------
void test_prologues_and_tamper_rejection()
{
    using namespace vise::core;

    const std::array<std::array<uint8_t, 16>, 6> verified_prologues = {
        kItemDbCreateCollectionImplPrologue,
        kItemDbCreateCollectionHandlerPrologue,
        kItemDbCreateCollectionFillPrologue,
        kItemDbIsItemBlockedHandlerPrologue,
        kItemDbCollectionSlotReaderPrologue,
        kItemDbGetItemShopCostHandlerPrologue,
    };

    for (const auto& expected : verified_prologues) {
        std::array<uint8_t, 24> code{};
        std::memcpy(code.data(), expected.data(), expected.size());
        CHECK(shop_catalog_prologue_matches(code.data(), code.size(), expected));
        CHECK(shop_catalog_prologue_matches(code.data(), 16u, expected));
        CHECK(shop_catalog_prologue_matches(code.data(), expected));

        // Short buffer rejected
        CHECK(!shop_catalog_prologue_matches(code.data(), 15u, expected));
        CHECK(!shop_catalog_prologue_matches(code.data(), 0u, expected));

        // Null pointer rejected
        CHECK(!shop_catalog_prologue_matches(nullptr, 16u, expected));
        CHECK(!shop_catalog_prologue_matches(nullptr, expected));

        // Single-bit tamper at start, middle, and end rejected
        for (const std::size_t idx : {std::size_t{0u}, std::size_t{7u}, std::size_t{15u}}) {
            auto tampered = code;
            tampered[idx] ^= 0x01u;
            CHECK(!shop_catalog_prologue_matches(tampered.data(), tampered.size(), expected));
            CHECK(!shop_catalog_prologue_matches(tampered.data(), expected));
        }
    }

    // Cross-checking distinct prologues must not match
    CHECK(!shop_catalog_prologue_matches(kItemDbCreateCollectionImplPrologue.data(),
                                         kItemDbIsItemBlockedHandlerPrologue));

    // Live probe of 0x03E8DA70: push rsi; push rdi; sub rsp, 0x38; cmp dword [rcx+0x10], 0
    constexpr uint8_t kShopCostProbe[16] = {
        0x56u, 0x57u, 0x48u, 0x83u, 0xECu, 0x38u, 0x83u, 0x79u,
        0x10u, 0x00u, 0x48u, 0x89u, 0xCEu, 0x78u, 0x4Eu, 0x48u
    };
    CHECK(kItemDbGetItemShopCostHandlerRva == 0x03E8DA70u);
    CHECK(std::memcmp(kItemDbGetItemShopCostHandlerPrologue.data(), kShopCostProbe, 16u) == 0);
    CHECK(kItemDbGetItemShopCostHandlerPrologue[6] == 0x83u);
    CHECK(kItemDbGetItemShopCostHandlerPrologue[7] == 0x79u);
    CHECK(kItemDbGetItemShopCostHandlerPrologue[8] == 0x10u);
    CHECK(kItemDbGetItemShopCostHandlerPrologue[9] == 0x00u);
    CHECK(kItemDbShopCostPriceOffset == 0xFFFFFFFFu);
    CHECK(!shop_cost_price_store_enabled());
}

// ---------------------------------------------------------------------------
// 2. Owner isolation, deduplication, add/remove/clear_owner
// ---------------------------------------------------------------------------
void test_registration_owner_isolation_and_dedup()
{
    using namespace vise::core;

    ShopCatalogManager mgr;

    // Invalid item hash 0 rejected
    ShopItemRegistration invalid{};
    invalid.item_hash = 0u;
    invalid.owner_tag = 10u;
    CHECK(mgr.add_item(invalid) == VISE_ERR_INVALID_ARG);
    CHECK(mgr.remove_item(10u, 0u) == VISE_ERR_INVALID_ARG);
    CHECK(mgr.item_count() == 0u);

    // Register items under two owners
    CHECK(mgr.add_item({0x11110001u, 100u, 0u, 2500, true, 0xAA01u}) == VISE_OK);
    CHECK(mgr.add_item({0x11110002u, 100u, 0x04u, -1, false, 0xAA01u}) == VISE_OK);
    CHECK(mgr.add_item({0x11110001u, 200u, 0u, 5000, false, 0xAA02u}) == VISE_OK);
    CHECK(mgr.item_count() == 3u);
    CHECK(mgr.owner_item_count(100u) == 2u);
    CHECK(mgr.owner_item_count(200u) == 1u);

    // Deduplicate by (owner_tag, item_hash) -> updates in place without growing count
    CHECK(mgr.add_item({0x11110002u, 100u, 0x08u, 900, true, 0xAA03u}) == VISE_OK);
    CHECK(mgr.item_count() == 3u);
    CHECK(mgr.owner_item_count(100u) == 2u);
    CHECK(mgr.is_force_unlocked(0x11110002u));
    CHECK(mgr.get_price_override(0x11110002u) == 900);

    // Owner 200 cannot remove owner 100's item 0x11110002u
    CHECK(mgr.remove_item(200u, 0x11110002u) == VISE_ERR_NOT_FOUND);
    CHECK(mgr.owner_item_count(100u) == 2u);

    // Removing (100, 0x11110001u) leaves owner 200's entry intact
    CHECK(mgr.remove_item(100u, 0x11110001u) == VISE_OK);
    CHECK(mgr.remove_item(100u, 0x11110001u) == VISE_ERR_NOT_FOUND);
    CHECK(mgr.owner_item_count(100u) == 1u);
    CHECK(mgr.owner_item_count(200u) == 1u);

    // clear_owner only clears that owner's items
    CHECK(mgr.clear_owner(100u) == 1u);
    CHECK(mgr.clear_owner(100u) == 0u);
    CHECK(mgr.owner_item_count(100u) == 0u);
    CHECK(mgr.owner_item_count(200u) == 1u);
    CHECK(mgr.item_count() == 1u);

    mgr.clear_all();
    CHECK(mgr.item_count() == 0u);
}

// ---------------------------------------------------------------------------
// 3. Stock deduping + multi-slot injection across slots 0..4 + restore
// ---------------------------------------------------------------------------
void test_slot_stock_dedup_and_multi_slot_injection()
{
    using namespace vise::core;

    ShopCatalogManager mgr;

    std::array<FakeCollectionSlot, kItemDbCollectionSlotCount> pool{};
    std::array<std::vector<uint32_t>, kItemDbCollectionSlotCount> stock_arrays = {{
        {0xA0000001u, 0xA0000002u, 0xA0000003u},
        {0xB0000001u, 0xB0000002u},
        {0xC0000001u},
        {0xD0000001u, 0xD0000002u, 0xD0000003u, 0xD0000004u},
        {0xE0000001u, 0xE0000002u},
    }};
    const auto stock_snapshots = stock_arrays;

    for (std::size_t i = 0u; i < kItemDbCollectionSlotCount; ++i) {
        pool[i].init(stock_arrays[i].data(),
                     static_cast<uint16_t>(stock_arrays[i].size()),
                     16u,
                     static_cast<int32_t>(i),
                     1u);
    }

    // Register an item already present in slot 0 stock -> slot 0 must NOT be mutated
    CHECK(mgr.add_item({0xA0000002u, 1u, 0u, -1, true, 0u}) == VISE_OK);
    const auto dup_only = mgr.apply_to_collection_slot(&pool[0], 0u, 0xFFu);
    CHECK(!dup_only.applied);
    CHECK(dup_only.stock_count == 3u);
    CHECK(dup_only.injected_count == 0u);
    CHECK(dup_only.final_count == 3u);
    CHECK(pool[0].hashes() == stock_arrays[0].data());
    CHECK(pool[0].count() == 3u);

    // Register two brand-new custom weapons, plus a duplicate of the first from a second owner
    CHECK(mgr.add_item({0xF1000001u, 1u, 0u, 1200, true, 0u}) == VISE_OK);
    CHECK(mgr.add_item({0xF1000002u, 1u, 0u, 3400, true, 0u}) == VISE_OK);
    CHECK(mgr.add_item({0xF1000001u, 2u, 0u, 1500, true, 0u}) == VISE_OK);

    // Apply across all 5 slots 0..4
    for (std::size_t i = 0u; i < kItemDbCollectionSlotCount; ++i) {
        const auto res = mgr.apply_to_collection_slot(&pool[i], i, 0u);
        CHECK(res.applied);
        CHECK(res.stock_count == stock_arrays[i].size());
        // Slot 0 already has 0xA0000002u, so only 2 new hashes (0xF1000001u, 0xF1000002u).
        // Slots 1..4 do not have 0xA0000002u, so all 3 unique custom hashes are appended.
        const uint16_t expected_injected = (i == 0u) ? 2u : 3u;
        CHECK(res.injected_count == expected_injected);
        CHECK(res.final_count == static_cast<uint16_t>(stock_arrays[i].size() + expected_injected));

        // Slot header updated safely; game buffer pointer replaced, metadata untouched
        CHECK(pool[i].hashes() != nullptr);
        CHECK(pool[i].hashes() != stock_arrays[i].data());
        CHECK(pool[i].count() == res.final_count);
        CHECK(pool[i].capacity() == 16u);
        CHECK(pool[i].slot_id() == static_cast<int32_t>(i));
        CHECK(pool[i].active() == 1u);

        // Verify stock items come first verbatim
        const uint32_t* out = pool[i].hashes();
        for (std::size_t k = 0u; k < stock_arrays[i].size(); ++k) {
            CHECK(out[k] == stock_snapshots[i][k]);
        }
        // Verify custom hashes appended cleanly without cross-owner duplicates
        const std::size_t base = stock_arrays[i].size();
        if (i == 0u) {
            CHECK(out[base + 0u] == 0xF1000001u);
            CHECK(out[base + 1u] == 0xF1000002u);
        } else {
            CHECK(out[base + 0u] == 0xA0000002u);
            CHECK(out[base + 1u] == 0xF1000001u);
            CHECK(out[base + 2u] == 0xF1000002u);
        }

        // Game's original stock array must remain completely unmutated
        CHECK(stock_arrays[i] == stock_snapshots[i]);
    }

    // Re-applying to an already patched slot must remain idempotent and preserve original pointer
    const auto reapply = mgr.apply_to_collection_slot(&pool[0], 0u, 0u);
    CHECK(reapply.applied);
    CHECK(reapply.stock_count == 3u);
    CHECK(reapply.injected_count == 2u);
    CHECK(reapply.final_count == 5u);

    // Restore single slot 2 explicitly
    CHECK(mgr.restore_collection_slot(&pool[2], 2u));
    CHECK(pool[2].hashes() == stock_arrays[2].data());
    CHECK(pool[2].count() == stock_arrays[2].size());
    CHECK(!mgr.restore_collection_slot(&pool[2], 2u));

    // Restore remaining 4 slots via restore_pool
    CHECK(mgr.restore_pool(pool.data()) == 4u);
    for (std::size_t i = 0u; i < kItemDbCollectionSlotCount; ++i) {
        CHECK(pool[i].hashes() == stock_arrays[i].data());
        CHECK(pool[i].count() == stock_arrays[i].size());
    }
    CHECK(mgr.restore_pool(pool.data()) == 0u);
}

// ---------------------------------------------------------------------------
// 4. Filter mask filtering
// ---------------------------------------------------------------------------
void test_filter_mask_filtering()
{
    using namespace vise::core;

    ShopCatalogManager mgr;
    // Wildcard (0) matches everything; bit 0x04 matches collections with bit 0x04;
    // mask 0x14 requires both 0x10 and 0x04.
    CHECK(mgr.add_item({0x30000001u, 1u, 0x00u, -1, true, 0u}) == VISE_OK);
    CHECK(mgr.add_item({0x30000002u, 1u, 0x04u, -1, true, 0u}) == VISE_OK);
    CHECK(mgr.add_item({0x30000003u, 1u, 0x14u, -1, true, 0u}) == VISE_OK);

    std::vector<uint32_t> stock = {0x99990001u};
    FakeCollectionSlot slot{};

    // Mask 0x02: only wildcard matches
    slot.init(stock.data(), 1u, 8u, 0, 1u);
    auto r1 = mgr.apply_to_collection_slot(&slot, 0u, 0x02u);
    CHECK(r1.applied && r1.injected_count == 1u && r1.final_count == 2u);
    CHECK(slot.hashes()[1] == 0x30000001u);
    CHECK(mgr.restore_collection_slot(&slot, 0u));

    // Mask 0x04: wildcard + 0x04 match
    slot.init(stock.data(), 1u, 8u, 0, 1u);
    auto r2 = mgr.apply_to_collection_slot(&slot, 0u, 0x04u);
    CHECK(r2.applied && r2.injected_count == 2u && r2.final_count == 3u);
    CHECK(slot.hashes()[1] == 0x30000001u);
    CHECK(slot.hashes()[2] == 0x30000002u);
    CHECK(mgr.restore_collection_slot(&slot, 0u));

    // Mask 0x16 (bits 0x10 | 0x04 | 0x02): all three match
    slot.init(stock.data(), 1u, 8u, 0, 1u);
    auto r3 = mgr.apply_to_collection_slot(&slot, 0u, 0x16u);
    CHECK(r3.applied && r3.injected_count == 3u && r3.final_count == 4u);
    CHECK(slot.hashes()[3] == 0x30000003u);
    CHECK(mgr.restore_collection_slot(&slot, 0u));

    // Remove wildcard; now mask 0x02 matches nothing -> slot stays untouched
    CHECK(mgr.remove_item(1u, 0x30000001u) == VISE_OK);
    slot.init(stock.data(), 1u, 8u, 0, 1u);
    auto r4 = mgr.apply_to_collection_slot(&slot, 0u, 0x02u);
    CHECK(!r4.applied && r4.injected_count == 0u && r4.final_count == 1u);
    CHECK(slot.hashes() == stock.data());
}

// ---------------------------------------------------------------------------
// 5. Force-unlock & price override
// ---------------------------------------------------------------------------
void test_force_unlock_and_price_override()
{
    using namespace vise::core;

    ShopCatalogManager mgr;
    CHECK(!mgr.is_force_unlocked(0u));
    CHECK(!mgr.is_force_unlocked(0x44440001u));
    CHECK(mgr.get_price_override(0x44440001u) == -1);

    CHECK(mgr.add_item({0x44440001u, 10u, 0u, -1, false, 0u}) == VISE_OK);
    CHECK(!mgr.is_force_unlocked(0x44440001u));
    CHECK(mgr.get_price_override(0x44440001u) == -1);

    // Second owner unlocks the same item and sets a price override
    CHECK(mgr.add_item({0x44440001u, 20u, 0u, 750, true, 0u}) == VISE_OK);
    CHECK(mgr.is_force_unlocked(0x44440001u));
    CHECK(mgr.get_price_override(0x44440001u) == 750);

    // Removing owner 20 reverts unlock and price override
    CHECK(mgr.clear_owner(20u) == 1u);
    CHECK(!mgr.is_force_unlocked(0x44440001u));
    CHECK(mgr.get_price_override(0x44440001u) == -1);

    int32_t looked = 77;
    CHECK(!mgr.lookup_price_override(0u, looked));
    CHECK(looked == 77);
    CHECK(!mgr.lookup_price_override(0x44440001u, looked));
    CHECK(looked == 77);

    // 0 is a real override. A later -1 update does not hide an earlier price.
    CHECK(mgr.add_item({0x44440001u, 10u, 0u, 5, true, 0u}) == VISE_OK);
    CHECK(mgr.add_item({0x44440001u, 30u, 0u, 0, false, 0u}) == VISE_OK);
    CHECK(mgr.lookup_price_override(0x44440001u, looked));
    CHECK(looked == 0);
    CHECK(mgr.get_price_override(0x44440001u) == 0);
    CHECK(mgr.add_item({0x44440001u, 30u, 0u, -1, false, 0u}) == VISE_OK);
    CHECK(mgr.lookup_price_override(0x44440001u, looked));
    CHECK(looked == 5);
    CHECK(mgr.remove_item(10u, 0x44440001u) == VISE_OK);
    looked = 77;
    CHECK(!mgr.lookup_price_override(0x44440001u, looked));
    CHECK(looked == 77);
    CHECK(mgr.get_price_override(0x44440001u) == -1);

    // A negative other than the stored stock sentinel is not an override.
    CHECK(mgr.add_item({0x44440002u, 10u, 0u, -5, true, 0u}) == VISE_OK);
    looked = 41;
    CHECK(!mgr.lookup_price_override(0x44440002u, looked));
    CHECK(looked == 41);
    CHECK(mgr.clear_owner(10u) == 1u);
    CHECK(mgr.clear_owner(30u) == 1u);
    CHECK(!mgr.lookup_price_override(0x44440002u, looked));
    CHECK(looked == 41);
}

// ---------------------------------------------------------------------------
// 6. Observed collection ring buffer (16-entry wraparound)
// ---------------------------------------------------------------------------
void test_observed_collection_ring_buffer()
{
    using namespace vise::core;

    ShopCatalogManager mgr;
    CHECK(mgr.observed_count() == 0u);
    CHECK(mgr.total_observed() == 0u);

    ObservedShopCollection obs{};
    CHECK(!mgr.get_observed(0u, obs));
    CHECK(!mgr.get_latest_observed(obs));

    // Record 22 collections so the 16-entry ring wraps cleanly (retains seq 7..22)
    for (uint32_t i = 1u; i <= 22u; ++i) {
        std::array<uint8_t, 48> filter{};
        filter.fill(static_cast<uint8_t>(i));
        filter[0] = static_cast<uint8_t>(i ^ 0xA5u);

        std::array<uint32_t, 20> samples{};
        for (std::size_t s = 0u; s < samples.size(); ++s) {
            samples[s] = (i << 16u) | static_cast<uint32_t>(s);
        }

        mgr.record_observed_collection(i % kItemDbCollectionSlotCount,
                                       filter.data(),
                                       static_cast<uint16_t>(10u + i),
                                       samples.data(),
                                       samples.size(),
                                       0x100u + i);
    }

    CHECK(mgr.observed_count() == ShopCatalogManager::max_observed_collections);
    CHECK(mgr.total_observed() == 22u);

    // Chronological order: index 0 is seq 7, index 15 is seq 22
    for (std::size_t idx = 0u; idx < ShopCatalogManager::max_observed_collections; ++idx) {
        CHECK(mgr.get_observed(idx, obs));
        const uint32_t expected_seq = static_cast<uint32_t>(7u + idx);
        CHECK(obs.sequence == expected_seq);
        CHECK(obs.slot_index == (expected_seq % kItemDbCollectionSlotCount));
        CHECK(obs.stock_count == static_cast<uint16_t>(10u + expected_seq));
        CHECK(obs.filter_tag_mask == 0x100u + expected_seq);
        CHECK(obs.filter_bytes[0] == static_cast<uint8_t>(expected_seq ^ 0xA5u));
        CHECK(obs.filter_bytes[47] == static_cast<uint8_t>(expected_seq));
        CHECK(obs.sample_count == ShopCatalogManager::max_sample_hashes);
        CHECK(obs.sample_hashes[0] == (expected_seq << 16u));
        CHECK(obs.sample_hashes[15] == ((expected_seq << 16u) | 15u));
    }

    CHECK(!mgr.get_observed(16u, obs));
    CHECK(mgr.get_latest_observed(obs));
    CHECK(obs.sequence == 22u);

    // Null filter & sample pointers are handled safely
    mgr.record_observed_collection(0u, nullptr, 0u, nullptr, 5u, 0u);
    CHECK(mgr.get_latest_observed(obs));
    CHECK(obs.sequence == 23u);
    CHECK(obs.sample_count == 0u);
    CHECK(obs.filter_bytes[0] == 0u);
}

// ---------------------------------------------------------------------------
// 7. Capacity cap (256 items) & null/out-of-range boundary guards
// ---------------------------------------------------------------------------
void test_capacity_and_boundary_guards()
{
    using namespace vise::core;

    ShopCatalogManager mgr;

    for (uint32_t i = 0u; i < ShopCatalogManager::max_custom_items; ++i) {
        CHECK(mgr.add_item({0x70000001u + i, 1u, 0u, -1, true, 0u}) == VISE_OK);
    }
    CHECK(mgr.item_count() == ShopCatalogManager::max_custom_items);

    // 257th distinct item rejected
    CHECK(mgr.add_item({0x71000001u, 1u, 0u, -1, true, 0u}) == VISE_ERR_OUT_OF_MEMORY);

    // Updating an existing item at capacity succeeds
    CHECK(mgr.add_item({0x70000001u, 1u, 0x02u, 420, false, 0u}) == VISE_OK);
    CHECK(mgr.item_count() == ShopCatalogManager::max_custom_items);

    // Removing one frees room for a new item
    CHECK(mgr.remove_item(1u, 0x70000001u) == VISE_OK);
    CHECK(mgr.add_item({0x71000001u, 1u, 0u, -1, true, 0u}) == VISE_OK);
    CHECK(mgr.item_count() == ShopCatalogManager::max_custom_items);

    // Null slot, out-of-range slot index, null hash ptr, and zero count guards
    CHECK(!mgr.apply_to_collection_slot(nullptr, 0u, 0u).applied);

    std::vector<uint32_t> stock = {0x12345678u};
    FakeCollectionSlot slot{};
    slot.init(stock.data(), 1u, 4u, 0, 1u);
    CHECK(!mgr.apply_to_collection_slot(&slot, kItemDbCollectionSlotCount, 0u).applied);
    CHECK(!mgr.apply_to_collection_slot(&slot, 99u, 0u).applied);

    slot.init(nullptr, 4u, 4u, 0, 1u);
    CHECK(!mgr.apply_to_collection_slot(&slot, 0u, 0u).applied);

    slot.init(stock.data(), 0u, 4u, 0, 1u);
    CHECK(!mgr.apply_to_collection_slot(&slot, 0u, 0u).applied);

    CHECK(!mgr.restore_collection_slot(nullptr, 0u));
    CHECK(!mgr.restore_collection_slot(&slot, kItemDbCollectionSlotCount));
    CHECK(mgr.restore_pool(nullptr) == 0u);
}

// ---------------------------------------------------------------------------
// 8. C ABI vtable (api()) round-trip and defensive checks
// ---------------------------------------------------------------------------
void test_c_abi_vtable()
{
    using namespace vise::core;

    ShopCatalogManager mgr;
    const vise_shop_catalog_api_v1* api = mgr.api();
    CHECK(api != nullptr);
    CHECK(api->size == sizeof(vise_shop_catalog_api_v1));
    CHECK(api->version == VISE_SHOP_CATALOG_API_VERSION);
    CHECK(api->ctx == &mgr);
    CHECK(api->is_available(api->ctx) == 0);
    CHECK(api->get_observed_count(api->ctx) == 0u);

    mgr.set_available(true);
    CHECK(api->is_available(api->ctx) == 1);

    // Defensive null / ABI mismatch guards
    CHECK(api->add_item(nullptr, 1u, nullptr) == VISE_ERR_INVALID_ARG);
    CHECK(api->add_item(api->ctx, 1u, nullptr) == VISE_ERR_INVALID_ARG);
    CHECK(api->remove_item(nullptr, 1u, 0x1234u) == VISE_ERR_INVALID_ARG);
    CHECK(api->clear_owner(nullptr, 1u) == 0u);
    CHECK(api->is_available(nullptr) == 0);
    CHECK(api->get_observed_count(nullptr) == 0u);
    CHECK(api->observed_collections != nullptr);
    uint32_t snap_count = 9u;
    CHECK(api->observed_collections(nullptr, nullptr, 0u, &snap_count) == VISE_ERR_INVALID_ARG);
    CHECK(snap_count == 9u);
    CHECK(api->observed_collections(api->ctx, nullptr, 0u, nullptr) == VISE_ERR_INVALID_ARG);

    constexpr auto kBaseBytes =
        static_cast<uint32_t>(offsetof(vise_shop_catalog_api_v1, observed_collections));
    constexpr auto kSnapshotBytes = static_cast<uint32_t>(
        kBaseBytes + sizeof(vise_shop_catalog_api_v1::observed_collections));
    vise_shop_catalog_api_v1 legacy = *api;
    legacy.size = kBaseBytes;
    CHECK(legacy.size < sizeof(vise_shop_catalog_api_v1));
    CHECK(legacy.size < kSnapshotBytes);
    CHECK(legacy.get_observed_count(legacy.ctx) == 0u);

    vise_shop_item_v1 bad_size{};
    bad_size.size = 4u;
    bad_size.item_hash = 0x55550001u;
    CHECK(api->add_item(api->ctx, 77u, &bad_size) == VISE_ERR_ABI_MISMATCH);

    vise_shop_item_v1 item{};
    item.size = sizeof(vise_shop_item_v1);
    item.item_hash = 0x55550001u;
    item.filter_mask_match = 0x04u;
    item.price_override = 1800;
    item.force_unlock = 1u;
    item.category_hash = 0x99990001u;
    CHECK(api->add_item(api->ctx, 77u, &item) == VISE_OK);
    CHECK(mgr.is_force_unlocked(0x55550001u));
    CHECK(mgr.get_price_override(0x55550001u) == 1800);

    mgr.record_observed_collection(1u, nullptr, 3u, nullptr, 0u, 0x04u);
    CHECK(api->get_observed_count(api->ctx) == 1u);

    CHECK(api->remove_item(api->ctx, 77u, 0x55550001u) == VISE_OK);
    CHECK(api->remove_item(api->ctx, 77u, 0x55550001u) == VISE_ERR_NOT_FOUND);

    CHECK(api->add_item(api->ctx, 77u, &item) == VISE_OK);
    CHECK(api->clear_owner(api->ctx, 77u) == 1u);
    CHECK(mgr.item_count() == 0u);
}

void fill_observed_record(vise_shop_observed_collection_v1& record)
{
    record = vise_shop_observed_collection_v1{};
    record.size = static_cast<uint32_t>(sizeof(record));
    record.collection_id = 0xDEADBEEFu;
}

// ---------------------------------------------------------------------------
// 9. Observed-collection snapshot and lookup_price_override
// ---------------------------------------------------------------------------
void test_observed_snapshot_and_price_lookup()
{
    using namespace vise::core;

    ShopCatalogManager mgr;
    const vise_shop_catalog_api_v1* api = mgr.api();
    uint32_t count = 7u;
    CHECK(api->observed_collections(api->ctx, nullptr, 0u, &count) == VISE_OK);
    CHECK(count == 0u);
    CHECK(api->observed_collections(api->ctx, nullptr, 1u, &count) == VISE_ERR_INVALID_ARG);
    CHECK(count == 0u);

    std::array<uint8_t, kItemDbFilterBytesSize> filter{};
    filter[0] = 0x11u;
    filter[3] = 0xABu;
    filter[47] = 0x22u;
    const uint32_t samples[3] = {0xA1u, 0xA2u, 0xA3u};
    mgr.record_observed_collection(1u, filter.data(), 4u, samples, 3u, 0x15u);
    mgr.record_observed_collection(3u, nullptr, 0u, nullptr, 0u, 0u);

    std::array<vise_shop_observed_collection_v1, 4> out{};
    for (auto& record : out)
        fill_observed_record(record);
    count = 7u;
    CHECK(api->observed_collections(api->ctx, out.data(), 4u, &count) == VISE_OK);
    CHECK(count == 2u);
    CHECK(out[0].collection_id == 1u);
    CHECK(out[0].filter_hash == 0x15u);
    CHECK(out[0].item_count == 4u);
    CHECK(out[0].sample_count == 3u);
    CHECK(out[0].sequence == 1u);
    CHECK(out[0].reserved0 == 0u);
    CHECK(out[0].filter_bytes[0] == 0x11u);
    CHECK(out[0].filter_bytes[3] == 0xABu);
    CHECK(out[0].filter_bytes[47] == 0x22u);
    CHECK(out[0].sample_hashes[0] == 0xA1u);
    CHECK(out[0].sample_hashes[1] == 0xA2u);
    CHECK(out[0].sample_hashes[2] == 0xA3u);
    CHECK(out[0].sample_hashes[3] == 0u);
    CHECK(out[1].collection_id == 3u);
    CHECK(out[1].filter_hash == 0u);
    CHECK(out[1].item_count == 0u);
    CHECK(out[1].sample_count == 0u);
    CHECK(out[1].sequence == 2u);
    CHECK(out[1].filter_bytes[0] == 0u);
    CHECK(out[1].sample_hashes[0] == 0u);
    CHECK(out[2].collection_id == 0xDEADBEEFu);

    for (auto& record : out)
        fill_observed_record(record);
    count = 7u;
    CHECK(api->observed_collections(api->ctx, out.data(), 1u, &count) == VISE_OK);
    CHECK(count == 1u);
    CHECK(out[0].sequence == 2u);
    CHECK(out[0].collection_id == 3u);
    CHECK(out[1].collection_id == 0xDEADBEEFu);

    out[0].size = 4u;
    out[1].size = static_cast<uint32_t>(sizeof(out[1]));
    count = 0xFFFFFFFFu;
    CHECK(api->observed_collections(api->ctx, out.data(), 2u, &count) == VISE_ERR_ABI_MISMATCH);
    CHECK(count == 0xFFFFFFFFu);
    CHECK(out[1].collection_id == 0xDEADBEEFu);

    for (uint32_t i = 3u; i <= 20u; ++i) {
        mgr.record_observed_collection(i % kItemDbCollectionSlotCount, nullptr,
                                       static_cast<uint16_t>(i), nullptr, 0u, i);
    }
    std::array<vise_shop_observed_collection_v1, VISE_SHOP_OBSERVED_MAX> window{};
    for (auto& record : window)
        fill_observed_record(record);
    count = 0u;
    CHECK(api->observed_collections(api->ctx, window.data(), 100u, &count) == VISE_OK);
    CHECK(count == VISE_SHOP_OBSERVED_MAX);
    CHECK(window[0].sequence == 5u);
    CHECK(window[15].sequence == 20u);
    CHECK(window[15].collection_id == (20u % kItemDbCollectionSlotCount));
    CHECK(window[15].item_count == 20u);
    CHECK(window[15].filter_hash == 20u);

    mgr.clear_all();
    count = 4u;
    CHECK(api->observed_collections(api->ctx, window.data(), 16u, &count) == VISE_OK);
    CHECK(count == 0u);
    int32_t price = 9;
    CHECK(!mgr.lookup_price_override(0x44440001u, price));
    CHECK(price == 9);
}

// ---------------------------------------------------------------------------
// 10. Thread-safety smoke test
// ---------------------------------------------------------------------------
void test_concurrent_access()
{
    using namespace vise::core;

    ShopCatalogManager mgr;
    std::vector<std::thread> workers;
    workers.reserve(4u);

    for (uint64_t t = 1u; t <= 4u; ++t) {
        workers.emplace_back([&mgr, t]() {
            for (uint32_t i = 1u; i <= 32u; ++i) {
                const uint32_t hash = static_cast<uint32_t>((t << 24u) | i);
                (void)mgr.add_item({hash, t, 0u, static_cast<int32_t>(i * 10u), true, 0u});
                (void)mgr.is_force_unlocked(hash);
                int32_t price = -1;
                (void)mgr.lookup_price_override(hash, price);
                mgr.record_observed_collection(i % kItemDbCollectionSlotCount, nullptr, 4u, nullptr, 0u, i);
                (void)mgr.observed_count();
                vise_shop_observed_collection_v1 row{};
                row.size = static_cast<uint32_t>(sizeof(row));
                uint32_t snap = 0u;
                (void)mgr.copy_observed_collections(&row, 1u, &snap);
            }
        });
    }

    for (auto& w : workers) {
        w.join();
    }

    CHECK(mgr.item_count() == 128u);
    CHECK(mgr.observed_count() == ShopCatalogManager::max_observed_collections);
    CHECK(mgr.total_observed() == 128u);
    for (uint64_t t = 1u; t <= 4u; ++t) {
        CHECK(mgr.clear_owner(t) == 32u);
    }
    CHECK(mgr.item_count() == 0u);
}

} // namespace

int main()
{
    test_prologues_and_tamper_rejection();
    test_registration_owner_isolation_and_dedup();
    test_slot_stock_dedup_and_multi_slot_injection();
    test_filter_mask_filtering();
    test_force_unlock_and_price_override();
    test_observed_collection_ring_buffer();
    test_capacity_and_boundary_guards();
    test_c_abi_vtable();
    test_observed_snapshot_and_price_lookup();
    test_concurrent_access();

    if (g_failures != 0) {
        std::fprintf(stderr, "shop_catalog_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("shop_catalog_tests: all checks passed\n");
    return 0;
}
