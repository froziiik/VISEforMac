#pragma once

#include "saved_entities_io.hpp"
#include "vehicle_handling.hpp"

namespace vise_menu {

inline constexpr std::size_t kMaxGarageMods = 256;
inline constexpr std::size_t kMaxGarageLightGroups = 64;

struct GarageLight {
    uint32_t group = 0;
    bool on = false;
};

struct GarageVehicle {
    std::string name;
    uint64_t model_hash = 0;
    std::string model_name;
    // The paint finish and colors are encoded by the game's shop item hashes.
    uint32_t primary_paint = 0;
    uint32_t secondary_paint = 0;
    uint32_t pearlescent_paint = 0;
    uint32_t tertiary_paint = 0;
    std::string plate_text;
    int plate_type = 3;
    uint32_t plate_style = 0;
    // Keep every installed item, including wheel finishes, neon kits, and tuning.
    std::vector<uint32_t> mods;
    std::vector<GarageLight> lights;
    VehicleHandlingTuning handling;
    float dirt = 0.0f;
    float interior_dirt = 0.0f;
    float engine_health = 1.0f;
    float body_health = 1.0f;
    float tank_health = 1.0f;
};

// Saved garage uses the shared 256-slot ceiling (saved_entities::kMaxEntries).
class GarageStore : public saved_entities::Store<GarageVehicle> {
public:
    GarageStore();
};

struct GarageRestore {
    GarageVehicle saved;
    std::vector<uint32_t> removals;
    std::size_t next = 0;
    double removal_deadline = 0.0;
    double verify_deadline = 0.0;
    bool failed = false;
};

struct GarageHandling {
    vise::NativeHandle handle{};
    VehicleHandlingTuning tuning;
    VehicleStanceController stance;
};

} // namespace vise_menu
