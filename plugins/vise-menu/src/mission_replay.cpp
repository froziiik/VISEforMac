#include "mission_replay.hpp"

#include "scarlett_runtime.hpp"

#include <vise/script_program_1021.hpp>

#include <atomic>
#include <cstring>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace vise_menu::missions {

namespace {

#if defined(_WIN32)
constexpr uintptr_t kMissionFlagSetterRva        = 0x03E95DE0u; // MISC::SET_MISSION_FLAG core setter

std::atomic<uintptr_t> g_mission_flag_cached_base{0u};
std::atomic<uintptr_t> g_mission_flag_cached_addr{0u};

[[nodiscard]] bool is_readable_range(uintptr_t addr, size_t len) noexcept {
    if (addr < 0x10000u || len == 0u) {
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) == 0) {
        return false;
    }
    if (mbi.State != MEM_COMMIT) {
        return false;
    }
    const DWORD prot = mbi.Protect & 0xFFu;
    const bool readable =
        prot == PAGE_READONLY || prot == PAGE_READWRITE ||
        prot == PAGE_WRITECOPY || prot == PAGE_EXECUTE_READ ||
        prot == PAGE_EXECUTE_READWRITE || prot == PAGE_EXECUTE_WRITECOPY;
    if (!readable || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0u) {
        return false;
    }
    const uintptr_t region_end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return addr + len <= region_end;
}

bool resolve_mission_flag_addr_seh(uintptr_t setter_addr, uintptr_t& out_flag_addr) noexcept {
    out_flag_addr = 0u;
    __try {
        if (!is_readable_range(setter_addr, 15u)) {
            return false;
        }
        const auto* code = reinterpret_cast<const uint8_t*>(setter_addr);
        // Verified 1.0.2.1 pattern: cmp [rip+d], cl; je +6; mov [rip+d], cl; ret
        if (code[0] != 0x38u || code[1] != 0x0Du || code[6] != 0x74u || code[7] != 0x06u ||
            code[8] != 0x88u || code[9] != 0x0Du || code[14] != 0xC3u) {
            return false;
        }
        int32_t cmp_disp = 0;
        int32_t mov_disp = 0;
        std::memcpy(&cmp_disp, code + 2, sizeof(cmp_disp));
        std::memcpy(&mov_disp, code + 10, sizeof(mov_disp));
        const uintptr_t flag_addr = static_cast<uintptr_t>(
            static_cast<int64_t>(setter_addr + 6u) + static_cast<int64_t>(cmp_disp));
        const uintptr_t flag_addr2 = static_cast<uintptr_t>(
            static_cast<int64_t>(setter_addr + 14u) + static_cast<int64_t>(mov_disp));
        if (flag_addr != flag_addr2 || !is_readable_range(flag_addr, 1u)) {
            return false;
        }
        out_flag_addr = flag_addr;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out_flag_addr = 0u;
        return false;
    }
}

bool read_mission_flag_cached_seh(uintptr_t flag_addr, bool& out_active) noexcept {
    __try {
        out_active = (*reinterpret_cast<const volatile uint8_t*>(flag_addr) != 0u);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}


#endif

} // namespace

bool read_mission_flag_1021(bool& out_active) noexcept {
    out_active = false;
#if defined(_WIN32)
    const uintptr_t base = scarlett::game_image_base();
    if (base == 0u || !scarlett::is_exec_rva(kMissionFlagSetterRva)) {
        return false;
    }
    uintptr_t flag_addr = 0u;
    if (g_mission_flag_cached_base.load(std::memory_order_acquire) == base) {
        flag_addr = g_mission_flag_cached_addr.load(std::memory_order_acquire);
    }
    if (flag_addr == 0u) {
        if (!resolve_mission_flag_addr_seh(base + kMissionFlagSetterRva, flag_addr)) {
            return false;
        }
        g_mission_flag_cached_addr.store(flag_addr, std::memory_order_release);
        g_mission_flag_cached_base.store(base, std::memory_order_release);
    }
    if (!read_mission_flag_cached_seh(flag_addr, out_active)) {
        g_mission_flag_cached_base.store(0u, std::memory_order_release);
        g_mission_flag_cached_addr.store(0u, std::memory_order_release);
        return false;
    }
    return true;
#else
    return false;
#endif
}

bool inspect_loaded_script_program_1021(uint32_t script_hash, ScriptProgramInfo& out_info) noexcept {
    out_info = {};
#if defined(_WIN32)
    if (script_hash == 0u) {
        return false;
    }
    const uintptr_t base = scarlett::game_image_base();
    if (base == 0u) {
        return false;
    }
    vise::core::ScriptProgramInfo result{};
    if (!vise::core::inspect_loaded_program_1021(base, script_hash, result)) {
        return false;
    }
    out_info.loaded = result.loaded;
    out_info.has_first_entry = result.first_entry_valid;
    out_info.script_hash = result.script_hash;
    out_info.entry_count = result.entry_count;
    out_info.first_entry_hash = result.first_entry_hash;
    out_info.first_entry_pc = result.first_entry_pc;
    out_info.first_entry_arg_count = result.first_entry_arg_count;
    return true;
#else
    (void)script_hash;
    return false;
#endif
}

} // namespace vise_menu::missions
