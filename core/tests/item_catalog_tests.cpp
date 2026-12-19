#include <vise/item_catalog.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* expr, int line)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

constexpr uint32_t kLow = 0x10000001u;
constexpr uint32_t kCamera = 0xA6023444u;
constexpr uint32_t kHigh = 0xF0000001u;
constexpr uint32_t kIcon = 0x11111111u;
constexpr uint32_t kModel = 0x22222222u;
constexpr uint32_t kIconOverride = 0x33333333u;
constexpr uint32_t kModelOverride = 0x44444444u;
constexpr uint32_t kSentinel = 0x13579BDFu;
constexpr uint32_t kNestSentinel = 0x51515151u;
constexpr uint32_t kOldLabel = 0x01010101u;

using vise::core::WheelArrayHeader;
using vise::core::WheelCatalogView;
using vise::core::WheelItemRecord;
using vise::core::WheelItemRequest;
using vise::core::ItemCatalog;

void write_u16(uint8_t* data, uint16_t value)
{
    std::memcpy(data, &value, sizeof(value));
}

void write_u32(uint8_t* data, uint32_t value)
{
    std::memcpy(data, &value, sizeof(value));
}

uint32_t read_u32(const uint8_t* data)
{
    uint32_t value = 0;
    std::memcpy(&value, data, sizeof(value));
    return value;
}

void write_ptr(uint8_t* data, const void* pointer)
{
    const auto bits = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(pointer));
    std::memcpy(data, &bits, sizeof(bits));
}

const void* read_ptr(const uint8_t* data)
{
    uint64_t bits = 0;
    std::memcpy(&bits, data, sizeof(bits));
    return reinterpret_cast<const void*>(static_cast<uintptr_t>(bits));
}

struct World {
    alignas(16) WheelArrayHeader items{};
    alignas(16) WheelArrayHeader extras{};
    alignas(16) WheelArrayHeader records{};
    alignas(16) WheelArrayHeader looks{};
    std::vector<uint8_t> items_bytes;
    std::vector<uint8_t> extras_bytes;
    std::vector<uint8_t> records_bytes;
    std::vector<uint8_t> looks_bytes;
    std::vector<uint8_t> extras_nest;
    std::vector<uint8_t> records_nest;
    std::vector<uint8_t> looks_nest;
    // Heap buffer so a moved World keeps the address stored in the records nest.
    std::vector<char> camera_name{'C', 'a', 'm', 'e', 'r', 'a', '\0'};
    uint8_t* items_data = nullptr;
    uint8_t* extras_data = nullptr;
    uint8_t* records_data = nullptr;
    uint8_t* looks_data = nullptr;
    uint16_t items_count = 0;
    uint16_t extras_count = 0;
    uint16_t records_count = 0;
    uint16_t looks_count = 0;
    uint16_t items_cap = 0;
    uint16_t extras_cap = 0;
    uint16_t records_cap = 0;
    uint16_t looks_cap = 0;
};

void bind(World& world)
{
    world.items = WheelArrayHeader{world.items_bytes.empty() ? nullptr : world.items_bytes.data(),
                                   world.items_count, world.items_cap};
    world.extras = WheelArrayHeader{world.extras_bytes.empty() ? nullptr : world.extras_bytes.data(),
                                    world.extras_count, world.extras_cap};
    world.records = WheelArrayHeader{world.records_bytes.empty() ? nullptr : world.records_bytes.data(),
                                     world.records_count, world.records_cap};
    world.looks = WheelArrayHeader{world.looks_bytes.empty() ? nullptr : world.looks_bytes.data(),
                                   world.looks_count, world.looks_cap};
    world.items_data = world.items.data;
    world.extras_data = world.extras.data;
    world.records_data = world.records.data;
    world.looks_data = world.looks.data;
}

WheelCatalogView view_of(World& world)
{
    WheelCatalogView view{};
    view.items = {&world.items, vise::core::kWheelItemsStride};
    view.extras = {&world.extras, vise::core::kWheelExtrasStride};
    view.records = {&world.records, vise::core::kWheelRecordsStride};
    view.looks = {&world.looks, vise::core::kWheelLooksStride};
    return view;
}

void fill_row_key(std::vector<uint8_t>& bytes, uint16_t stride, uint16_t index, uint32_t key)
{
    write_u32(bytes.data() + static_cast<std::size_t>(index) * stride, key);
}

World make_stock(uint16_t count, uint16_t capacity, const uint32_t* keys)
{
    World world{};
    world.items_count = count;
    world.extras_count = count;
    world.records_count = count;
    world.looks_count = count;
    world.items_cap = capacity;
    world.extras_cap = capacity;
    world.records_cap = capacity;
    world.looks_cap = capacity;
    world.items_bytes.assign(static_cast<std::size_t>(capacity) * vise::core::kWheelItemsStride, 0u);
    world.extras_bytes.assign(static_cast<std::size_t>(capacity) * vise::core::kWheelExtrasStride, 0u);
    world.records_bytes.assign(static_cast<std::size_t>(capacity) * vise::core::kWheelRecordsStride, 0u);
    world.looks_bytes.assign(static_cast<std::size_t>(capacity) * vise::core::kWheelLooksStride, 0u);

    world.extras_nest.assign(vise::core::kWheelExtrasNestStride, 0u);
    write_u32(world.extras_nest.data(), kCamera);
    write_u32(world.extras_nest.data() + 4u, kNestSentinel);
    write_u32(world.extras_nest.data() + 8u, kCamera);

    world.records_nest.assign(0x20u, 0u);
    write_u32(world.records_nest.data(), kOldLabel);
    write_u32(world.records_nest.data() + vise::core::kWheelRecordsNestIcon, kIcon);
    write_ptr(world.records_nest.data() + vise::core::kWheelRecordsNestNamePtr, world.camera_name.data());
    write_u32(world.records_nest.data() + 0x10u, kCamera);

    world.looks_nest.assign(0x10u, 0u);
    write_u32(world.looks_nest.data(), kModel);

    for (uint16_t i = 0; i < count; ++i) {
        const uint32_t key = keys[i];
        fill_row_key(world.items_bytes, vise::core::kWheelItemsStride, i, key);
        fill_row_key(world.extras_bytes, vise::core::kWheelExtrasStride, i, key);
        fill_row_key(world.records_bytes, vise::core::kWheelRecordsStride, i, key);
        fill_row_key(world.looks_bytes, vise::core::kWheelLooksStride, i, key);

        uint8_t* item = world.items_bytes.data() + static_cast<std::size_t>(i) * vise::core::kWheelItemsStride;
        write_u32(item + 0x04u, key == kCamera ? kCamera : 0x2222u);
        write_u32(item + vise::core::kWheelItemsExtraId, key == kCamera ? kCamera : key);
        write_u32(item + 0x14u, kSentinel);

        uint8_t* record = world.records_bytes.data() + static_cast<std::size_t>(i) * vise::core::kWheelRecordsStride;
        write_u32(record + vise::core::kWheelRecordsExtraId, key == kCamera ? kCamera : key);
        write_u32(record + vise::core::kWheelRecordsInlineName, kOldLabel);
        write_u32(record + vise::core::kWheelRecordsInlineIcon, kIcon);

        uint8_t* look = world.looks_bytes.data() + static_cast<std::size_t>(i) * vise::core::kWheelLooksStride;
        write_u32(look + vise::core::kWheelLooksExtraId, key == kCamera ? kCamera : key);
        write_u32(look + vise::core::kWheelLooksInlineModel, kModel);
    }

    uint16_t camera = 0;
    bool found = false;
    for (uint16_t i = 0; i < count; ++i) {
        if (keys[i] == kCamera) {
            camera = i;
            found = true;
            break;
        }
    }
    if (found) {
        uint8_t* extra = world.extras_bytes.data() + static_cast<std::size_t>(camera) * vise::core::kWheelExtrasStride;
        write_ptr(extra + vise::core::kWheelExtrasNestPtr, world.extras_nest.data());
        write_u16(extra + vise::core::kWheelExtrasNestCount, 1u);

        uint8_t* record = world.records_bytes.data() + static_cast<std::size_t>(camera) * vise::core::kWheelRecordsStride;
        write_ptr(record + vise::core::kWheelRecordsNestPtr, world.records_nest.data());
        write_u32(record + vise::core::kWheelRecordsNestSize, static_cast<uint32_t>(world.records_nest.size()));

        uint8_t* look = world.looks_bytes.data() + static_cast<std::size_t>(camera) * vise::core::kWheelLooksStride;
        write_ptr(look + vise::core::kWheelLooksNestPtr, world.looks_nest.data());
        write_u32(look + vise::core::kWheelLooksNestSize, static_cast<uint32_t>(world.looks_nest.size()));
    }

    bind(world);
    return world;
}

World make_default()
{
    const uint32_t keys[] = {kLow, kCamera, kHigh};
    return make_stock(3u, 8u, keys);
}

struct Snapshot {
    std::vector<uint8_t> items;
    std::vector<uint8_t> extras;
    std::vector<uint8_t> records;
    std::vector<uint8_t> looks;
    std::vector<uint8_t> extras_nest;
    std::vector<uint8_t> records_nest;
    std::vector<uint8_t> looks_nest;
    std::string camera_name;
};

Snapshot take(const World& world)
{
    Snapshot snap{};
    snap.items = world.items_bytes;
    snap.extras = world.extras_bytes;
    snap.records = world.records_bytes;
    snap.looks = world.looks_bytes;
    snap.extras_nest = world.extras_nest;
    snap.records_nest = world.records_nest;
    snap.looks_nest = world.looks_nest;
    snap.camera_name.assign(world.camera_name.data(), world.camera_name.size());
    return snap;
}

void expect_stock_untouched(const World& world, const Snapshot& before)
{
    CHECK(world.items_bytes == before.items);
    CHECK(world.extras_bytes == before.extras);
    CHECK(world.records_bytes == before.records);
    CHECK(world.looks_bytes == before.looks);
    CHECK(world.extras_nest == before.extras_nest);
    CHECK(world.records_nest == before.records_nest);
    CHECK(world.looks_nest == before.looks_nest);
    CHECK(std::strcmp(world.camera_name.data(), before.camera_name.c_str()) == 0);
}

void expect_headers_same(const World& world)
{
    CHECK(world.items.data == world.items_data);
    CHECK(world.extras.data == world.extras_data);
    CHECK(world.records.data == world.records_data);
    CHECK(world.looks.data == world.looks_data);
    CHECK(world.items.count == world.items_count);
    CHECK(world.extras.count == world.extras_count);
    CHECK(world.records.count == world.records_count);
    CHECK(world.looks.count == world.looks_count);
    CHECK(world.items.capacity == world.items_cap);
    CHECK(world.extras.capacity == world.extras_cap);
    CHECK(world.records.capacity == world.records_cap);
    CHECK(world.looks.capacity == world.looks_cap);
}

const uint8_t* row_at(const WheelArrayHeader& header, uint16_t stride, uint32_t key, uint16_t* index)
{
    for (uint16_t i = 0; i < header.count; ++i) {
        const uint8_t* row = header.data + static_cast<std::size_t>(i) * stride;
        if (read_u32(row) == key) {
            if (index != nullptr)
                *index = i;
            return row;
        }
    }
    return nullptr;
}

bool keys_are(const WheelArrayHeader& header, uint16_t stride, const uint32_t* keys, uint16_t count)
{
    if (header.count != count || header.data == nullptr)
        return false;
    for (uint16_t i = 0; i < count; ++i) {
        if (read_u32(header.data + static_cast<std::size_t>(i) * stride) != keys[i])
            return false;
    }
    return true;
}

WheelItemRequest request_for(uint32_t id, const char* name)
{
    WheelItemRequest request{};
    request.item_id = id;
    request.name = name;
    request.icon_hash = kIconOverride;
    request.model_hash = kModelOverride;
    return request;
}

void test_clone_does_not_mutate_stock()
{
    World world = make_default();
    const Snapshot before = take(world);
    ItemCatalog catalog{};
    auto view = view_of(world);
    uint32_t id = 0;
    const auto request = request_for(0xFFFFFF04u, "Field Kit");
    CHECK(catalog.register_item(view, request, id) == VISE_OK);
    CHECK(id == 0xFFFFFF04u);
    CHECK(catalog.is_registered(id));
    CHECK(catalog.registered_count() == 1u);
    expect_stock_untouched(world, before);
    CHECK(std::strcmp(world.camera_name.data(), "Camera") == 0);

    CHECK(world.items.data != world.items_data);
    CHECK(world.extras.data != world.extras_data);
    CHECK(world.records.data != world.records_data);
    CHECK(world.looks.data != world.looks_data);
    CHECK(world.items.count == 4u);
    CHECK(world.extras.count == 4u);
    CHECK(world.records.count == 4u);
    CHECK(world.looks.count == 4u);
    CHECK(world.items.capacity == 8u);
    CHECK(world.extras.capacity == 8u);

    const uint32_t order[] = {kLow, kCamera, kHigh, 0xFFFFFF04u};
    CHECK(keys_are(world.items, vise::core::kWheelItemsStride, order, 4u));
    CHECK(keys_are(world.extras, vise::core::kWheelExtrasStride, order, 4u));
    CHECK(keys_are(world.records, vise::core::kWheelRecordsStride, order, 4u));
    CHECK(keys_are(world.looks, vise::core::kWheelLooksStride, order, 4u));

    const uint8_t* item = row_at(world.items, vise::core::kWheelItemsStride, id, nullptr);
    CHECK(item != nullptr);
    CHECK(read_u32(item + vise::core::kWheelItemsExtraId) == id);
    CHECK(read_u32(item + 0x04u) == kCamera);
    CHECK(read_u32(item + 0x14u) == kSentinel);

    const uint8_t* camera_item = row_at(world.items, vise::core::kWheelItemsStride, kCamera, nullptr);
    CHECK(camera_item != nullptr);
    CHECK(read_u32(camera_item + vise::core::kWheelItemsExtraId) == kCamera);

    const uint8_t* extra = row_at(world.extras, vise::core::kWheelExtrasStride, id, nullptr);
    CHECK(extra != nullptr);
    const auto* extra_nest = static_cast<const uint8_t*>(read_ptr(extra + vise::core::kWheelExtrasNestPtr));
    CHECK(extra_nest != nullptr);
    CHECK(extra_nest != world.extras_nest.data());
    CHECK(read_u32(extra_nest) == id);
    CHECK(read_u32(extra_nest + 4u) == kNestSentinel);
    CHECK(read_u32(extra_nest + 8u) == kCamera);

    const uint32_t label = vise::core::wheel_item_name_label(id);
    CHECK(label != 0u);
    CHECK(catalog.label_of(id) == label);
    CHECK(catalog.name_of(id) != nullptr);
    CHECK(std::strcmp(catalog.name_of(id), "Field Kit") == 0);

    const uint8_t* record = row_at(world.records, vise::core::kWheelRecordsStride, id, nullptr);
    CHECK(record != nullptr);
    CHECK(read_u32(record + vise::core::kWheelRecordsExtraId) == id);
    CHECK(read_u32(record + vise::core::kWheelRecordsInlineName) == label);
    CHECK(read_u32(record + vise::core::kWheelRecordsInlineIcon) == kIconOverride);
    const auto* record_nest = static_cast<const uint8_t*>(read_ptr(record + vise::core::kWheelRecordsNestPtr));
    CHECK(record_nest != nullptr);
    CHECK(record_nest != world.records_nest.data());
    CHECK(read_u32(record_nest) == label);
    CHECK(read_u32(record_nest + vise::core::kWheelRecordsNestIcon) == kIconOverride);
    CHECK(std::strcmp(static_cast<const char*>(read_ptr(record_nest + vise::core::kWheelRecordsNestNamePtr)),
                      "Field Kit") == 0);
    CHECK(read_u32(record_nest + 0x10u) == kCamera);

    const uint8_t* camera_record = row_at(world.records, vise::core::kWheelRecordsStride, kCamera, nullptr);
    CHECK(camera_record != nullptr);
    CHECK(read_ptr(camera_record + vise::core::kWheelRecordsNestPtr) == world.records_nest.data());
    CHECK(read_u32(camera_record + vise::core::kWheelRecordsInlineIcon) == kIcon);

    const uint8_t* look = row_at(world.looks, vise::core::kWheelLooksStride, id, nullptr);
    CHECK(look != nullptr);
    CHECK(read_u32(look + vise::core::kWheelLooksExtraId) == id);
    CHECK(read_u32(look + vise::core::kWheelLooksInlineModel) == kModelOverride);
    const auto* look_nest = static_cast<const uint8_t*>(read_ptr(look + vise::core::kWheelLooksNestPtr));
    CHECK(look_nest != nullptr);
    CHECK(look_nest != world.looks_nest.data());
    CHECK(read_u32(look_nest) == kModelOverride);

    const char* saved = catalog.name_of(id);
    const uint8_t* still = world.items.data;
    const uint16_t still_count = world.items.count;
    uint32_t again = 0;
    CHECK(catalog.register_item(view, request, again) == VISE_OK);
    CHECK(again == id);
    CHECK(world.items.data == still);
    CHECK(world.items.count == still_count);
    CHECK(world.items.data != world.items_data);
    CHECK(catalog.register_item(view, request, again) == VISE_OK);
    CHECK(world.items.data == still);
    CHECK(world.items.count == still_count);
    CHECK(catalog.name_of(id) == saved);
    CHECK(std::strcmp(saved, "Field Kit") == 0);
    expect_stock_untouched(world, before);

    WheelItemRecord listed[4]{};
    uint32_t listed_count = 99u;
    CHECK(catalog.list_registered(listed, 4u, &listed_count) == VISE_OK);
    CHECK(listed_count == 1u);
    CHECK(listed[0].item_id == id);
    CHECK(listed[0].template_id == kCamera);
    CHECK(listed[0].icon_hash == kIconOverride);
    CHECK(listed[0].model_hash == kModelOverride);
    CHECK(listed[0].name_label == label);
    CHECK(listed[0].name != nullptr);
    CHECK(std::strcmp(listed[0].name, "Field Kit") == 0);
}

void test_insert_positions_and_sequence()
{
    const uint32_t start_id = 0x00000010u;
    const uint32_t middle_id = 0xB0000000u;
    const uint32_t end_id = 0xFFFFFF04u;

    {
        World world = make_default();
        ItemCatalog catalog{};
        auto view = view_of(world);
        uint32_t id = 0;
        WheelItemRequest request{};
        request.item_id = start_id;
        CHECK(catalog.register_item(view, request, id) == VISE_OK);
        const uint32_t order[] = {start_id, kLow, kCamera, kHigh};
        CHECK(keys_are(world.items, vise::core::kWheelItemsStride, order, 4u));
    }
    {
        World world = make_default();
        ItemCatalog catalog{};
        auto view = view_of(world);
        uint32_t id = 0;
        WheelItemRequest request{};
        request.item_id = middle_id;
        CHECK(catalog.register_item(view, request, id) == VISE_OK);
        const uint32_t order[] = {kLow, kCamera, middle_id, kHigh};
        CHECK(keys_are(world.records, vise::core::kWheelRecordsStride, order, 4u));
    }
    {
        World world = make_default();
        ItemCatalog catalog{};
        auto view = view_of(world);
        uint32_t id = 0;
        WheelItemRequest request{};
        request.item_id = end_id;
        CHECK(catalog.register_item(view, request, id) == VISE_OK);
        const uint32_t order[] = {kLow, kCamera, kHigh, end_id};
        CHECK(keys_are(world.looks, vise::core::kWheelLooksStride, order, 4u));
    }

    World world = make_default();
    const Snapshot before = take(world);
    ItemCatalog catalog{};
    auto view = view_of(world);
    uint32_t first = 0;
    uint32_t second = 0;
    uint32_t third = 0;
    WheelItemRequest a{};
    a.item_id = end_id;
    WheelItemRequest b{};
    b.item_id = middle_id;
    WheelItemRequest c{};
    c.item_id = start_id;
    CHECK(catalog.register_item(view, a, first) == VISE_OK);
    CHECK(catalog.register_item(view, b, second) == VISE_OK);
    CHECK(catalog.register_item(view, c, third) == VISE_OK);
    const uint32_t order[] = {start_id, kLow, kCamera, middle_id, kHigh, end_id};
    CHECK(keys_are(world.items, vise::core::kWheelItemsStride, order, 6u));
    CHECK(keys_are(world.extras, vise::core::kWheelExtrasStride, order, 6u));
    CHECK(world.items.count == 6u);

    const uint8_t* end_row = row_at(world.items, vise::core::kWheelItemsStride, end_id, nullptr);
    const uint8_t* middle_row = row_at(world.items, vise::core::kWheelItemsStride, middle_id, nullptr);
    CHECK(end_row != nullptr && middle_row != nullptr);
    CHECK(read_u32(end_row + vise::core::kWheelItemsExtraId) == end_id);
    CHECK(read_u32(middle_row + vise::core::kWheelItemsExtraId) == middle_id);
    CHECK(read_u32(end_row + 0x04u) == kCamera);
    CHECK(read_u32(middle_row + 0x04u) == kCamera);
    const uint8_t* camera = row_at(world.items, vise::core::kWheelItemsStride, kCamera, nullptr);
    CHECK(camera != nullptr);
    CHECK(read_u32(camera + vise::core::kWheelItemsExtraId) == kCamera);
    expect_stock_untouched(world, before);
    CHECK(catalog.registered_count() == 3u);
}

void test_keeps_template_presentation_without_overrides()
{
    World world = make_default();
    const Snapshot before = take(world);
    ItemCatalog catalog{};
    auto view = view_of(world);
    uint32_t id = 0;
    WheelItemRequest request{};
    request.item_id = 0xB0000001u;
    CHECK(catalog.register_item(view, request, id) == VISE_OK);
    CHECK(catalog.name_of(id) == nullptr);
    CHECK(catalog.label_of(id) == 0u);

    const uint8_t* record = row_at(world.records, vise::core::kWheelRecordsStride, id, nullptr);
    CHECK(record != nullptr);
    CHECK(read_u32(record + vise::core::kWheelRecordsInlineName) == kOldLabel);
    CHECK(read_u32(record + vise::core::kWheelRecordsInlineIcon) == kIcon);
    const auto* nest = static_cast<const uint8_t*>(read_ptr(record + vise::core::kWheelRecordsNestPtr));
    CHECK(nest != nullptr);
    CHECK(nest != world.records_nest.data());
    CHECK(read_u32(nest) == kOldLabel);
    CHECK(read_u32(nest + vise::core::kWheelRecordsNestIcon) == kIcon);
    CHECK(read_ptr(nest + vise::core::kWheelRecordsNestNamePtr) == world.camera_name.data());

    const uint8_t* look = row_at(world.looks, vise::core::kWheelLooksStride, id, nullptr);
    CHECK(look != nullptr);
    CHECK(read_u32(look + vise::core::kWheelLooksInlineModel) == kModel);
    const auto* look_nest = static_cast<const uint8_t*>(read_ptr(look + vise::core::kWheelLooksNestPtr));
    CHECK(look_nest != nullptr);
    CHECK(read_u32(look_nest) == kModel);
    expect_stock_untouched(world, before);
}

void test_rejections_leave_tables_alone()
{
    World world = make_default();
    const Snapshot before = take(world);
    ItemCatalog catalog{};
    auto view = view_of(world);
    uint32_t id = 0xABCDu;

    WheelItemRequest zero{};
    CHECK(catalog.register_item(view, zero, id) == VISE_ERR_INVALID_ARG);
    expect_headers_same(world);
    expect_stock_untouched(world, before);

    WheelItemRequest bad_name{};
    bad_name.item_id = 0x10u;
    bad_name.name = "bad\nname";
    CHECK(catalog.register_item(view, bad_name, id) == VISE_ERR_INVALID_ARG);
    expect_headers_same(world);

    WheelItemRequest stock{};
    stock.item_id = kLow;
    CHECK(catalog.register_item(view, stock, id) == VISE_ERR_ALREADY_REGISTERED);
    expect_headers_same(world);
    CHECK(!catalog.is_registered(kLow));

    WheelItemRequest missing{};
    missing.item_id = 0x10u;
    missing.template_id = 0xDEADBEEFu;
    CHECK(catalog.register_item(view, missing, id) == VISE_ERR_NOT_FOUND);
    expect_headers_same(world);
    expect_stock_untouched(world, before);

    World partial = make_default();
    const uint32_t other[] = {0x11111111u, 0x22222222u, 0x33333333u};
    for (uint16_t i = 0; i < 3u; ++i)
        fill_row_key(partial.looks_bytes, vise::core::kWheelLooksStride, i, other[i]);
    bind(partial);
    const Snapshot partial_before = take(partial);
    ItemCatalog partial_catalog{};
    auto partial_view = view_of(partial);
    WheelItemRequest camera_item{};
    camera_item.item_id = 0x10u;
    CHECK(partial_catalog.register_item(partial_view, camera_item, id) == VISE_ERR_NOT_FOUND);
    CHECK(partial.items.data == partial.items_data);
    CHECK(partial.items.count == partial.items_count);
    expect_stock_untouched(partial, partial_before);

    World messy = make_default();
    fill_row_key(messy.items_bytes, vise::core::kWheelItemsStride, 0u, kHigh);
    fill_row_key(messy.items_bytes, vise::core::kWheelItemsStride, 1u, kCamera);
    fill_row_key(messy.items_bytes, vise::core::kWheelItemsStride, 2u, kLow);
    bind(messy);
    ItemCatalog messy_catalog{};
    auto messy_view = view_of(messy);
    CHECK(messy_catalog.register_item(messy_view, camera_item, id) == VISE_ERR_INVALID_ARG);
    CHECK(messy.items.data == messy.items_data);
    CHECK(messy.items.count == messy.items_count);

    World overflow = make_default();
    overflow.items.count = 4u;
    overflow.items.capacity = 3u;
    ItemCatalog overflow_catalog{};
    auto overflow_view = view_of(overflow);
    CHECK(overflow_catalog.register_item(overflow_view, camera_item, id) == VISE_ERR_INVALID_ARG);
    CHECK(overflow.items.data == overflow.items_data);

    World empty_data = make_default();
    empty_data.items.data = nullptr;
    empty_data.items.count = 1u;
    ItemCatalog empty_catalog{};
    auto empty_view = view_of(empty_data);
    CHECK(empty_catalog.register_item(empty_view, camera_item, id) == VISE_ERR_INVALID_ARG);

    World bad_stride = make_default();
    ItemCatalog stride_catalog{};
    auto stride_view = view_of(bad_stride);
    stride_view.items.stride = 0x41u;
    CHECK(stride_catalog.register_item(stride_view, camera_item, id) == VISE_ERR_INVALID_ARG);
    CHECK(bad_stride.items.data == bad_stride.items_data);

    World null_header = make_default();
    ItemCatalog null_catalog{};
    auto null_view = view_of(null_header);
    null_view.records.header = nullptr;
    CHECK(null_catalog.register_item(null_view, camera_item, id) == VISE_ERR_INVALID_ARG);

    World huge = make_default();
    huge.looks.capacity = 4097u;
    ItemCatalog huge_catalog{};
    auto huge_view = view_of(huge);
    CHECK(huge_catalog.register_item(huge_view, camera_item, id) == VISE_ERR_INVALID_ARG);
    CHECK(huge.items.data == huge.items_data);
    CHECK(huge.looks.data == huge.looks_data);
}

void test_capacity_growth()
{
    const uint32_t keys[] = {kCamera, kHigh};
    World world = make_stock(2u, 2u, keys);
    const Snapshot before = take(world);
    ItemCatalog catalog{};
    auto view = view_of(world);
    uint32_t id = 0;
    WheelItemRequest request{};
    request.item_id = 0xFFFFFF04u;
    CHECK(catalog.register_item(view, request, id) == VISE_OK);
    CHECK(world.items.count == 3u);
    CHECK(world.items.capacity >= 3u);
    CHECK(world.items.capacity == 4u);
    CHECK(world.extras.capacity == 4u);
    CHECK(world.records.capacity == 4u);
    CHECK(world.looks.capacity == 4u);
    CHECK(world.items.data != world.items_data);
    expect_stock_untouched(world, before);
    const uint32_t order[] = {kCamera, kHigh, 0xFFFFFF04u};
    CHECK(keys_are(world.items, vise::core::kWheelItemsStride, order, 3u));
}

void test_full_table_is_out_of_memory()
{
    constexpr uint16_t kCount = 4096u;
    std::vector<uint32_t> keys(kCount);
    for (uint16_t i = 0; i < kCount; ++i) {
        if (i < 2000u)
            keys[i] = static_cast<uint32_t>(i) + 1u;
        else if (i == 2000u)
            keys[i] = kCamera;
        else
            keys[i] = kCamera + static_cast<uint32_t>(i - 2000u);
    }
    World world = make_stock(kCount, kCount, keys.data());
    const uint8_t* items_data = world.items.data;
    const uint16_t items_count = world.items.count;
    ItemCatalog catalog{};
    auto view = view_of(world);
    uint32_t id = 0;
    WheelItemRequest request{};
    request.item_id = 0xFFFFFFF0u;
    CHECK(catalog.register_item(view, request, id) == VISE_ERR_OUT_OF_MEMORY);
    CHECK(world.items.data == items_data);
    CHECK(world.items.count == items_count);
    CHECK(world.extras.count == kCount);
    CHECK(world.records.data == world.records_data);
    CHECK(!catalog.is_registered(request.item_id));
}

void test_oversized_nest_is_left_shared()
{
    World world = make_default();
    const Snapshot before = take(world);
    uint8_t* camera = nullptr;
    for (uint16_t i = 0; i < world.extras_count; ++i) {
        uint8_t* row = world.extras_bytes.data() + static_cast<std::size_t>(i) * vise::core::kWheelExtrasStride;
        if (read_u32(row) == kCamera)
            camera = row;
    }
    CHECK(camera != nullptr);
    write_u16(camera + vise::core::kWheelExtrasNestCount, 200u);
    bind(world);
    const Snapshot skipped = take(world);

    ItemCatalog catalog{};
    auto view = view_of(world);
    uint32_t id = 0;
    WheelItemRequest request{};
    request.item_id = 0x10u;
    CHECK(catalog.register_item(view, request, id) == VISE_OK);
    const uint8_t* extra = row_at(world.extras, vise::core::kWheelExtrasStride, id, nullptr);
    CHECK(extra != nullptr);
    CHECK(read_ptr(extra + vise::core::kWheelExtrasNestPtr) == world.extras_nest.data());
    CHECK(world.extras_nest == skipped.extras_nest);
    CHECK(world.items_bytes == before.items);
    CHECK(world.records_nest == before.records_nest);
}

bool reject_items(const void* bytes, std::size_t, void* user) noexcept
{
    const auto* world = static_cast<const World*>(user);
    return bytes != world->items_bytes.data();
}

bool reject_nest(const void* bytes, std::size_t, void* user) noexcept
{
    const auto* world = static_cast<const World*>(user);
    return bytes != world->extras_nest.data();
}

void test_readable_callback()
{
    World world = make_default();
    ItemCatalog catalog{};
    auto view = view_of(world);
    view.readable = &reject_items;
    view.readable_user = &world;
    uint32_t id = 0;
    WheelItemRequest request{};
    request.item_id = 0x10u;
    CHECK(catalog.register_item(view, request, id) == VISE_ERR_UNAVAILABLE);
    expect_headers_same(world);

    World nested = make_default();
    const Snapshot before = take(nested);
    ItemCatalog nested_catalog{};
    auto nested_view = view_of(nested);
    nested_view.readable = &reject_nest;
    nested_view.readable_user = &nested;
    CHECK(nested_catalog.register_item(nested_view, request, id) == VISE_OK);
    const uint8_t* extra = row_at(nested.extras, vise::core::kWheelExtrasStride, request.item_id, nullptr);
    CHECK(extra != nullptr);
    CHECK(read_ptr(extra + vise::core::kWheelExtrasNestPtr) == nested.extras_nest.data());
    CHECK(nested.extras_nest == before.extras_nest);
    const uint8_t* record = row_at(nested.records, vise::core::kWheelRecordsStride, request.item_id, nullptr);
    CHECK(record != nullptr);
    CHECK(read_ptr(record + vise::core::kWheelRecordsNestPtr) != nested.records_nest.data());
}

void test_custom_cap_and_restore()
{
    World world = make_default();
    const Snapshot before = take(world);
    ItemCatalog catalog{};
    auto view = view_of(world);
    for (uint32_t i = 0; i < vise::core::kWheelMaxCustom; ++i) {
        WheelItemRequest request{};
        request.item_id = 0xF1000000u + i;
        uint32_t id = 0;
        CHECK(catalog.register_item(view, request, id) == VISE_OK);
        CHECK(id == request.item_id);
    }
    CHECK(catalog.registered_count() == vise::core::kWheelMaxCustom);
    CHECK(world.items.count == static_cast<uint16_t>(3u + vise::core::kWheelMaxCustom));
    WheelItemRequest extra{};
    extra.item_id = 0xF2000000u;
    uint32_t ignored = 0;
    CHECK(catalog.register_item(view, extra, ignored) == VISE_ERR_OUT_OF_MEMORY);
    CHECK(world.items.count == static_cast<uint16_t>(3u + vise::core::kWheelMaxCustom));
    expect_stock_untouched(world, before);

    const uint8_t* grown = world.items.data;
    CHECK(grown != world.items_data);
    catalog.release();
    CHECK(world.items.data == world.items_data);
    CHECK(world.items.count == world.items_count);
    CHECK(world.items.capacity == world.items_cap);
    CHECK(world.extras.data == world.extras_data);
    CHECK(world.extras.count == world.extras_count);
    CHECK(world.records.data == world.records_data);
    CHECK(world.looks.data == world.looks_data);
    CHECK(world.looks.capacity == world.looks_cap);
    expect_stock_untouched(world, before);
    CHECK(catalog.is_registered(0xF1000000u));
}

void test_list_bounds()
{
    ItemCatalog catalog{};
    uint32_t count = 7u;
    CHECK(catalog.list_registered(nullptr, 0u, &count) == VISE_OK);
    CHECK(count == 0u);
    CHECK(catalog.list_registered(nullptr, 1u, &count) == VISE_ERR_INVALID_ARG);
    CHECK(catalog.list_registered(nullptr, 0u, nullptr) == VISE_ERR_INVALID_ARG);
    CHECK(!catalog.is_registered(0u));
}

} // namespace

int main()
{
    test_clone_does_not_mutate_stock();
    test_insert_positions_and_sequence();
    test_keeps_template_presentation_without_overrides();
    test_rejections_leave_tables_alone();
    test_capacity_growth();
    test_full_table_is_out_of_memory();
    test_oversized_nest_is_left_shared();
    test_readable_callback();
    test_custom_cap_and_restore();
    test_list_bounds();
    if (g_failures != 0) {
        std::fprintf(stderr, "%d item catalog failure(s)\n", g_failures);
        return 1;
    }
    std::printf("item catalog tests passed\n");
    return 0;
}
