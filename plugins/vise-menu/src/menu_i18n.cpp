#include "menu_i18n.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <system_error>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace vise_menu {

namespace {

#ifdef _WIN32
void i18n_module_anchor() noexcept {}

std::filesystem::path query_self_module_dir() {
    HMODULE self_mod = nullptr;
    if (::GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&i18n_module_anchor),
            &self_mod) == 0 ||
        self_mod == nullptr) {
        return {};
    }
    std::wstring buf(512u, L'\0');
    for (;;) {
        const DWORD copied = ::GetModuleFileNameW(self_mod, buf.data(), static_cast<DWORD>(buf.size()));
        if (copied == 0u) {
            return {};
        }
        if (copied < buf.size() - 1u) {
            buf.resize(copied);
            return std::filesystem::path(std::move(buf)).parent_path();
        }
        if (buf.size() >= 32768u) {
            return {};
        }
        buf.resize(buf.size() * 2u);
    }
}
#endif

bool is_safe_locale_file(const std::filesystem::path& p) noexcept {
    if (p.empty()) {
        return false;
    }
    for (const auto& part : p) {
        if (part == L"..") {
            return false;
        }
    }
    std::error_code ec;
    const auto st = std::filesystem::symlink_status(p, ec);
    if (ec || std::filesystem::is_symlink(st) || !std::filesystem::is_regular_file(st)) {
        return false;
    }
    const auto sz = std::filesystem::file_size(p, ec);
    return !ec && sz > 0u && sz <= kMaxLocaleFileBytes;
}

bool ensure_locales_dir(const std::filesystem::path& dir) {
    if (dir.empty()) {
        return false;
    }
    for (const auto& part : dir) {
        if (part == L"..") {
            return false;
        }
    }
    std::error_code ec;
    auto st = std::filesystem::symlink_status(dir, ec);
    if (st.type() == std::filesystem::file_type::not_found) {
        std::filesystem::create_directories(dir, ec);
        st = std::filesystem::symlink_status(dir, ec);
    }
    return !ec && std::filesystem::is_directory(st);
}

int hex_digit_value(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

bool parse_hex4(std::string_view s, std::size_t pos, std::uint32_t& out) noexcept {
    if (pos + 4u > s.size()) {
        return false;
    }
    std::uint32_t val = 0u;
    for (std::size_t i = 0u; i < 4u; ++i) {
        const int d = hex_digit_value(s[pos + i]);
        if (d < 0) {
            return false;
        }
        val = (val << 4u) | static_cast<std::uint32_t>(d);
    }
    out = val;
    return true;
}

void skip_ws(std::string_view s, std::size_t& pos) noexcept {
    while (pos < s.size() && std::isspace(static_cast<unsigned char>(s[pos]))) {
        ++pos;
    }
}

bool parse_json_utf8_string(std::string_view s, std::size_t& pos, std::string& out) {
    if (pos >= s.size() || s[pos] != '"') {
        return false;
    }
    ++pos;
    std::string res;
    while (pos < s.size()) {
        const char ch = s[pos++];
        if (ch == '"') {
            if (!is_valid_utf8(res)) {
                return false;
            }
            out = std::move(res);
            return true;
        }
        if (static_cast<unsigned char>(ch) < 0x20u) {
            return false;
        }
        if (ch == '\\') {
            if (pos >= s.size()) {
                return false;
            }
            const char esc = s[pos++];
            switch (esc) {
                case '"':  res.push_back('"');  break;
                case '\\': res.push_back('\\'); break;
                case '/':  res.push_back('/');  break;
                case 'b':  res.push_back('\b'); break;
                case 'f':  res.push_back('\f'); break;
                case 'n':  res.push_back('\n'); break;
                case 'r':  res.push_back('\r'); break;
                case 't':  res.push_back('\t'); break;
                case 'u': {
                    std::uint32_t u1 = 0u;
                    if (!parse_hex4(s, pos, u1)) {
                        return false;
                    }
                    pos += 4u;
                    if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
                        if (pos + 6u > s.size() || s[pos] != '\\' || s[pos + 1u] != 'u') {
                            return false;
                        }
                        std::uint32_t u2 = 0u;
                        if (!parse_hex4(s, pos + 2u, u2) || u2 < 0xDC00u || u2 > 0xDFFFu) {
                            return false;
                        }
                        pos += 6u;
                        const std::uint32_t cp =
                            0x10000u + (((u1 - 0xD800u) << 10u) | (u2 - 0xDC00u));
                        append_utf8_codepoint(res, cp);
                    } else if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
                        return false;
                    } else {
                        append_utf8_codepoint(res, u1);
                    }
                    break;
                }
                default:
                    return false;
            }
        } else {
            res.push_back(ch);
        }
    }
    return false;
}

bool skip_json_value(std::string_view s, std::size_t& pos) {
    skip_ws(s, pos);
    if (pos >= s.size()) {
        return false;
    }
    const char ch = s[pos];
    if (ch == '"') {
        std::string ignored;
        return parse_json_utf8_string(s, pos, ignored);
    }
    if (ch == '{' || ch == '[') {
        const char open_c = ch;
        const char close_c = (ch == '{') ? '}' : ']';
        int depth = 0;
        bool in_str = false;
        while (pos < s.size()) {
            const char c = s[pos++];
            if (in_str) {
                if (c == '\\') {
                    if (pos >= s.size()) return false;
                    ++pos;
                } else if (c == '"') {
                    in_str = false;
                }
            } else {
                if (c == '"') {
                    in_str = true;
                } else if (c == open_c) {
                    ++depth;
                } else if (c == close_c) {
                    --depth;
                    if (depth == 0) {
                        return true;
                    }
                }
            }
        }
        return false;
    }
    while (pos < s.size() && s[pos] != ',' && s[pos] != '}' && s[pos] != ']' &&
           !std::isspace(static_cast<unsigned char>(s[pos]))) {
        ++pos;
    }
    return true;
}

std::string default_display_name_for_code(std::string_view code) {
    if (code == "en")    return "English";
    if (code == "zh-CN") return "简体中文";
    if (code == "zh-TW") return "繁體中文";
    if (code == "ja")    return "日本語";
    if (code == "ko")    return "한국어";
    if (code == "fr")    return "Français";
    if (code == "de")    return "Deutsch";
    if (code == "es")    return "Español";
    if (code == "ru")    return "Русский";
    if (code == "pt-BR") return "Português (BR)";
    if (code == "it")    return "Italiano";
    if (code == "pl")    return "Polski";
    if (code == "tr")    return "Türkçe";
    return std::string(code);
}

// Complete, natural Simplified Chinese (zh-CN) translation table for vise-menu.
// Game proper nouns (vehicle models, peds, weapons, clothing items, Leonida landmarks)
// intentionally remain in English for immediate in-game recognition.
const std::unordered_map<std::string_view, std::string_view>& builtin_zh_cn_table() {
    static const std::unordered_map<std::string_view, std::string_view> kTable = {
        // -----------------------------------------------------------------
        // Menu UI Chrome, Status Banners, Search, Footer & HUD
        // -----------------------------------------------------------------
        {"MAIN", "主菜单"},
        {"MAIN MENU", "主菜单"},
        {"ON", "开"},
        {"OFF", "关"},
        {"On", "开"},
        {"Off", "关"},
        {"None", "无"},
        {"BACK", "返回"},
        {"BACK (B)", "返回 (B)"},
        {"BACK (Circle)", "返回 (Circle)"},
        {"Search catalog...", "搜索目录..."},
        {"FILTER: ", "筛选: "},
        {"INPUT", "输入"},
        {"ESC: CLEAR", "ESC: 清除"},
        {"ENTER / ESC", "回车确认 / ESC 取消"},
        {"/ or Ctrl+F", "/ 或 Ctrl+F"},
        {"TYPE...", "输入..."},
        {"No items available", "暂无可用项目"},
        {"No matching items", "无匹配项"},
        {"Waiting for game script thread (actions inactive)", "正在等待游戏脚本线程（操作暂未生效）"},
        {"Game script thread paused (actions pending)", "游戏脚本线程已暂停（操作排队中）"},
        {"Type name or 0xHash | Enter: Confirm | Backspace: Del | Esc: Cancel", "输入名称或 0xHash | 回车确认 | 退格删除 | Esc 取消"},
        {"Type to filter | Up/Down | PgUp/PgDn: Fast | Enter: Select | Esc: Clear", "输入筛选 | 上下选择 | PgUp/PgDn 翻页 | 回车确认 | Esc 清除"},
        {"Type to filter | Up/Down/PgUp/PgDn: Nav | Enter: Select | Esc: Clear", "输入筛选 | 上下/翻页导航 | 回车确认 | Esc 清除"},
        {"Arrows/D-Pad: Nav | PgUp/PgDn: Fast | Enter/A | Back/B | F4/", "方向键/十字键导航 | PgUp/PgDn 翻页 | 回车/A | 返回/B | F4/"},
        {"Arrows/D-Pad: Nav | Enter/A: Select | Back/B | F4/", "方向键/十字键导航 | 回车/A 选择 | 返回/B | F4/"},
        {"D-Pad/Stick: Nav | L1/R1: Page | Cross: Select | Circle: Back | F4/", "十字键/摇杆导航 | L1/R1 翻页 | Cross 选择 | Circle 返回 | F4/"},
        {"Cross: Select | Circle: Back | L1/R1: Step | F4/", "Cross 选择 | Circle 返回 | L1/R1 翻页 | F4/"},
        {"Active Controller", "当前手柄"},
        {"Arrows: Nav | PgUp/PgDn: Fast | Enter: Select | Back | F4: Hide", "方向键导航 | PgUp/PgDn 翻页 | 回车选择 | 退格返回 | F4 隐藏"},
        {"Arrows/PgUp/PgDn: Nav | Enter: Select | Backspace: Back | F4: Hide", "方向键/翻页导航 | 回车选择 | 退格返回 | F4 隐藏"},
        {"SPEED", "车速"},
        {"AREA", "区域"},
        {"HDG", "航向"},
        {"TIME", "时间"},
        {"NOCLIP", "穿墙"},
        {"FREECAM", "自由视角"},

        // -----------------------------------------------------------------
        // Main Menu Categories & Descriptions
        // -----------------------------------------------------------------
        {"Self Menu", "玩家选项"},
        {"Invincibility, movement, invisibility, noclip, and wallet cash.", "无敌、移速、隐身、穿墙飞行及现金管理。"},
        {"Wardrobe & Model Changer", "衣柜与模型切换"},
        {"Become ANY NPC/ped, copy outfits, equip live wardrobe presets/items, and adjust grooming.", "变身为任意 NPC/行人、复制穿搭、更换衣柜预设并调整外观细节。"},
        {"Wanted Level", "通缉等级"},
        {"Adjust or freeze wanted stars and crime response.", "调整或锁定通缉星级与警方响应。"},
        {"Vehicle Menu", "载具菜单"},
        {"Spawn vehicles, unlock, warp, repair, boost, nitrous, doors.", "刷车、解锁、传送入车、维修、加速、氮气、调校与姿态。"},
        {"Object Spawner", "物体生成器"},
        {"Human-scale world props, inspector (move/rotate/freeze/attach), and custom 0xHash spawning.", "生成世界道具、物体检查器（移动/旋转/冻结/附着）及自定义 0xHash。"},
        {"Weapon Menu", "武器菜单"},
        {"Acquire/equip individual weapons, infinite ammo, fun guns.", "获取与装备武器、无限弹药、伤害倍率与趣味武器。"},
        {"Teleport Menu", "传送菜单"},
        {"Waypoint warp (F6), verified landmarks, hops, saved spots.", "标点传送、莱昂尼达地标、方向瞬移与自定义坐标书签。"},
        {"Camera & Freecam", "相机与自由视角"},
        {"6-DoF freecam, live FOV, motion blur, and camera warp.", "六自由度自由视角、实时 FOV、动态模糊与第一人称视角。"},
        {"World & Time", "世界与时间"},
        {"Loaded weather presets, water, visual FX, traffic, clock.", "天气预设、水体波浪、画面滤镜、交通密度与游戏时钟。"},
        {"Luau Scripts", "Luau 脚本"},
        {"Live-enable, disable, hot-reload, and install .luau mods without alt-tabbing.", "无需切出游戏即可启用、禁用、热重载与安装 .luau 脚本模组。"},
        {"Extensions & Custom Menus", "扩展与自定义菜单"},
        {"Custom submenus, actions, and toggles registered by third-party C++ .asi plugins and .luau scripts.", "第三方 C++ .asi 插件与 .luau 脚本注册的自定义菜单与功能。"},
        {"Misc & Radio", "杂项与电台"},
        {"Radio skip, HUD/minimap visibility, and pause controls.", "电台切歌、HUD/小地图显示控制、实时诊断与暂停。"},
        {"Loadout Presets", "配置预设"},
        {"Save, apply, and delete JSON-backed vehicle/player loadouts.", "保存、应用与删除本地 JSON 载具/玩家配置方案。"},
        {"Settings", "菜单设置"},
        {"Menu theme, layout position, toggle key, and persistence.", "菜单语言、主题配色、布局缩放、快捷键与配置持久化。"},

        // -----------------------------------------------------------------
        // Submenu Subtitles
        // -----------------------------------------------------------------
        {"SELF MENU", "玩家选项"},
        {"WARDROBE & MODEL CHANGER", "衣柜与模型切换"},
        {"WANTED LEVEL", "通缉等级"},
        {"VEHICLE MENU", "载具菜单"},
        {"HANDLING & STANCE", "操控调校与姿态"},
        {"OBJECT SPAWNER", "物体生成器"},
        {"OBJECT INSPECTOR", "物体检查器"},
        {"WEAPON MENU", "武器菜单"},
        {"WEAPON LOADOUT PRESETS", "武器套装预设"},
        {"TELEPORT MENU", "传送菜单"},
        {"CAMERA & FREECAM", "相机与自由视角"},
        {"FREECAM / PHOTO MODE", "自由视角 / 拍照模式"},
        {"WORLD & TIME", "世界与时间"},
        {"WEATHER", "天气控制"},
        {"TIME OF DAY", "时间控制"},
        {"OCEAN & WATER", "海洋与水体"},
        {"VISUAL FX / POSTFX", "视觉特效 / 后期滤镜"},
        {"TRAFFIC & POPULATION", "交通与人口密度"},
        {"ZONES & PATHFIND", "区域与导航路径"},
        {"MISC & RADIO", "杂项与电台"},
        {"AUDIO & RADIO", "音频与电台"},
        {"LIVE DIAGNOSTICS", "实时诊断信息"},
        {"SETTINGS", "菜单设置"},
        {"SPAWN OPTIONS", "刷车选项"},
        {"MOD PARTS & COSMETICS (1.0.2.1)", "改装件与外观 (1.0.2.1)"},
        {"SIRENS, LIGHTS & APPEARANCE", "警笛、灯光与外观"},
        {"FAVORITE VEHICLES", "收藏载具"},
        {"VEHICLE PRESETS", "载具预设"},
        {"VEHICLE SEARCH & FILTER", "载具搜索与筛选"},
        {"PROTAGONIST (JASON <-> LUCIA)", "主角切换 (Jason <-> Lucia)"},
        {"CARRY / TELEKINESIS", "隔空抓取 / 念力投掷"},
        {"NEARBY NPC INSPECTOR", "附近 NPC 检查器"},
        {"OUTFIT PRESETS & LIVE ITEMS", "服装预设与实时物品"},
        {"STRIP / REMOVE BY SLOT TAG", "按槽位移除服装"},
        {"EXTENSIONS & CUSTOM MENUS", "扩展与自定义菜单"},
        {"WORLD POIS & SHOPS", "世界地标与商店"},
        {"ACQUIRE / EQUIP (106)", "获取 / 装备武器 (106)"},
        {"PISTOLS", "手枪"},
        {"REVOLVERS", "左轮手枪"},
        {"SMGS", "冲锋枪"},
        {"SHOTGUNS", "霰弹枪"},
        {"ASSAULT & TACTICAL", "突击与战术步枪"},
        {"SNIPERS", "狙击步枪"},
        {"HEAVY & LAUNCHERS", "重型武器与发射器"},
        {"EXPLOSIVES", "投掷物与爆炸物"},
        {"MELEE", "近战武器"},
        {"TOOLS & SPORTS", "工具与运动器材"},
        {"PED CATEGORY", "行人分类"},
        {"BODYGUARD CATEGORY", "保镖分类"},
        {"WARDROBE CATEGORY", "衣柜分类"},

        // -----------------------------------------------------------------
        // Section Headers
        // -----------------------------------------------------------------
        {"APPEARANCE", "外观与语言"},
        {"CONTROLS & QUICK HOTKEYS (OPT-IN)", "控制与快捷热键（可选）"},
        {"HUD, GAMEPAD & FEEDBACK", "HUD、手柄与反馈"},
        {"PERSISTENCE", "配置保存"},
        {"QUICK ACTIONS", "快捷操作"},
        {"SPAWNER & GARAGE", "刷车与车库"},
        {"PROTECTION & HANDLING", "防护与操控"},
        {"BOOST & NITROUS", "加速与氮气"},
        {"DOORS, LIGHTS & CONTROLS", "车门、灯光与控制"},
        {"HANDLING & DRIFT", "操控与漂移调校"},
        {"STANCE & WHEELS (1.0.2.1)", "底盘姿态与轮距倾角 (1.0.2.1)"},
        {"HANDLING PRESETS", "调校预设方案"},
        {"RESET & DIAGNOSTICS", "恢复原厂与状态"},
        {"RECOVERY & CURRENCY (WALLET / BANK / STASH)", "状态恢复与资金（钱包/银行/藏匿）"},
        {"COMBAT CHEATS & DAMAGE", "战斗增强与伤害"},
        {"FUN GUNS & SPECIAL AMMO", "趣味武器与特殊弹药"},
        {"WEAPONS & INVENTORY", "武器与背包"},
        {"1-CLICK WEAPON LOADOUTS", "一键武器套装"},
        {"WEAPON KITS", "武器组合包"},
        {"CUSTOM WEAPON LOADOUT", "自定义武器配置"},
        {"SELECT ONE WEAPON AT A TIME", "单件武器选择"},
        {"ACTIONS", "操作"},
        {"OPTIONS", "选项"},
        {"PROPERTIES", "属性"},
        {"TUNING", "参数微调"},
        {"CATEGORIES", "分类"},
        {"CUSTOM", "自定义"},
        {"MANAGE", "管理"},
        {"REMOVE", "移除"},
        {"LIVE STATUS", "实时状态"},
        {"PLAYER & REGION", "玩家与区域"},
        {"CURRENT VEHICLE", "当前载具"},
        {"WORLD & RUNTIME", "世界与运行时"},
        {"WORLD CONTROLS", "世界控制"},
        {"WEATHER CONTROLS", "天气控制"},
        {"STANDARD WEATHER PRESETS", "标准天气预设"},
        {"ATMOSPHERE PRESETS", "氛围组合预设"},
        {"CLOCK CONTROLS", "时钟控制"},
        {"OCEAN PRESETS", "海况预设"},
        {"FLOOD LEONIDA & WAVE SCALER", "水位与海浪倍率"},
        {"DENSITY MULTIPLIERS", "密度倍率"},
        {"AMBIENT SPAWNERS", "环境生成开关"},
        {"AREA CLEANUP", "区域清理"},
        {"BULK CLEANUP", "批量清理"},
        {"CAMERA ACTIONS", "相机操作"},
        {"FREECAM & PHOTO MODE", "自由视角与拍照模式"},
        {"FIRST-PERSON VIEW", "第一人称视角"},
        {"PHOTO MODE ENVIRONMENT", "拍照环境调整"},
        {"POSITION & TELEPORT", "坐标与传送"},
        {"MANAGE BOOKMARKS", "书签管理"},
        {"MANAGE SAVED SPOTS", "已存地点管理"},
        {"MANAGE SPAWNED", "已生成物体管理"},
        {"RADIO CONTROLS", "电台控制"},
        {"RADIO STATUS (1.0.2.1)", "电台状态 (1.0.2.1)"},
        {"EMERGENCY SIRENS", "紧急警笛"},
        {"LIGHTING CONTROLS", "灯光控制"},
        {"VERIFIED LIGHT-GROUP OVERRIDES", "车灯分组覆盖"},
        {"DIRT, ENGINE, NITROUS & DOORS", "污渍、引擎、氮气与车门"},
        {"LICENSE PLATE (8-CHAR MAX)", "自定义车牌（最多 8 字符）"},
        {"WINDOW TINT, ROOF, WHEELS & MUD", "车窗贴膜、敞篷、车轮与泥浆"},
        {"INSTALL VERIFIED MOD PARTS", "安装已验证改装件"},
        {"REMOVE VERIFIED MOD PARTS", "卸载已验证改装件"},
        {"SLOT INSPECTION", "槽位检查"},
        {"SPAWN OPTIONS", "刷车选项"},
        {"CUSTOMIZATION SUBMENUS", "外观与改装子菜单"},
        {"GROOMING & APPEARANCE", "角色清洁与表情"},
        {"OUTFITS & SNAPSHOTS", "服装与快照"},
        {"BECOME LIVE NPCS", "变身附近 NPC"},
        {"PROTAGONIST RECOVERY", "主角恢复"},
        {"POST-SWAP RECOVERY", "切换后恢复"},
        {"SQUAD MANAGEMENT", "小队管理"},
        {"RECRUIT & SPAWN (1.0.2.1 VERIFIED)", "招募与生成保镖"},
        {"ANIMPOSTFX STACKS (1.0.2.1)", "画面后期特效栈 (1.0.2.1)"},
        {"VISION MODES", "视觉模式"},
        {"TIMECYCLE MODIFIER", "滤镜修改器"},
        {"TIMECYCLE PRESETS", "滤镜预设"},
        {"TELEKINESIS / GRAVITY HOLD", "念力抓取 / 重力牵引"},
        {"SAVED LOADOUTS", "已保存配置"},
        {"CAPTURE & MANAGE", "保存与管理"},
        {"REGISTERED SUBMENUS", "已注册子菜单"},
        {"SCRIPT BRIDGE", "脚本桥接"},
        {"SCRIPTS FOLDER", "脚本目录"},
        {"SCRIPTS FOLDER ERROR", "脚本目录错误"},
        {"HOT-RELOAD ACTIVE", "热重载已启用"},
        {"NO EXTENSIONS REGISTERED", "暂无已注册扩展"},
        {"NO RECENT SPAWNS YET", "暂无最近刷车记录"},
        {"DANGER ZONE", "危险操作"},
        {"FEATURED PRESETS", "精选预设"},
        {"ROAD & PATHFIND UTILITIES", "道路与导航工具"},
        {"LIVE LOCATION & ROAD TELEMETRY", "实时位置与道路遥测"},
        {"MAP ZONE & QUICK POPULATION", "地图区域与人口快捷设置"},
        {"SEARCH ALL LOCATIONS", "搜索所有地点"},
        {"NPC CATEGORIES", "NPC 分类"},
        {"NPC INSPECTOR", "NPC 检查器"},
        {"ANIMALS & WILDLIFE", "动物与野生生物"},
        {"POLICE, SWAT & FIRST RESPONDERS", "警察、特警与救援人员"},
        {"PICK ANY NPC", "选择任意 NPC"},
        {"WORLD PROPS (HUMAN-SCALE)", "常见尺寸世界道具"},
        {"CUSTOM PROP", "自定义道具"},
        {"NUDGE (+/-0.5M)", "微调位置 (+/-0.5米)"},
        {"ROTATE (+/-15 DEG)", "旋转角度 (+/-15度)"},
        {"SELECT BOOKMARK TO DELETE", "选择要删除的书签"},
        {"MODES & QUICK PRESETS", "模式与快捷预设"},
        {"QUICK ITEMS", "快捷项目"},
        {"LIVE & CUSTOM", "实时与自定义"},
        {"INVENTORY SLOTS", "背包槽位"},
        {"LOCAL SKY & CARDINAL EXPLORE", "本地天空与方向探索"},

        // -----------------------------------------------------------------
        // Settings Page (Appearance, Language, Controls, HUD, Persistence)
        // -----------------------------------------------------------------
        {"Language", "界面语言"},
        {"Switches menu UI language immediately. Drop custom .json files into plugins/locales/ to add more languages.", "立即切换菜单界面语言。将自定义 .json 文件放入 plugins/locales/ 即可扩展更多语言。"},
        {"Reload Locale Files", "重新加载语言文件"},
        {"Rescans plugins/locales/*.json for community translation packs and overrides.", "重新扫描 plugins/locales/*.json 中的社区语言包与覆盖翻译。"},
        {"Theme", "主题配色"},
        {"Switches header banner and accent color palette.", "切换菜单顶栏与强调色配色方案。"},
        {"Classic Blue", "经典蓝"},
        {"Vice Dusk", "罪城暮光"},
        {"Crimson", "绯红"},
        {"Emerald", "翡翠绿"},
        {"Midnight", "暗夜金"},
        {"UI Scale", "界面缩放"},
        {"Scales menu dimensions, typography, speedometer, and telemetry HUD for 1440p/4K or Steam Deck.", "缩放菜单尺寸、字号、车速表和遥测栏，适配 2K/4K 或掌机屏幕。"},
        {"Font Size", "字体大小"},
        {"Scales menu text on top of UI Scale, without changing the menu's size.", "在界面缩放基础上单独调节文字大小，不改变菜单面板尺寸。"},
        {"Menu Opacity", "菜单透明度"},
        {"Picture Previews", "图片预览"},
        {"Show a picture beside supported menu entries using the game's own artwork.", "在支持的菜单项旁显示游戏自带的预览图片。"},
        {"Adjusts menu and HUD panel background opacity (80% to 100%) without dimming text readability.", "调节菜单与 HUD 面板背景不透明度（80%–100%），不影响文字清晰度。"},
        {"Menu Width", "菜单宽度"},
        {"Normalized menu width (0.18 to 0.30 of screen width).", "菜单占屏幕宽度的比例（0.18–0.30）。"},
        {"Position X", "水平位置 X"},
        {"Horizontal menu anchor (0.01 to 0.75).", "菜单水平停靠位置（0.01–0.75）。"},
        {"Position Y", "垂直位置 Y"},
        {"Vertical menu anchor (0.01 to 0.40).", "菜单垂直停靠位置（0.01–0.40）。"},
        {"Toggle Key", "呼出快捷键"},
        {"Primary hotkey to open or hide the menu.", "打开或隐藏菜单的主快捷键。"},
        {"Noclip Quick Hotkey", "穿墙快捷热键"},
        {"Freecam Quick Hotkey", "自由视角快捷热键"},
        {"Waypoint TP Quick Hotkey", "标点传送快捷热键"},
        {"Heal & Repair Quick Hotkey", "回血修车快捷热键"},
        {"First-Person Quick Hotkey", "第一人称快捷热键"},
        {"Live Telemetry HUD", "实时遥测信息栏"},
        {"Shows a compact corner HUD bar with XYZ coords, clock, wanted stars, noclip status, and FPS.", "在屏幕角落显示紧凑信息栏（坐标、时间、通缉星级、穿墙状态与帧率）。"},
        {"Speedometer HUD", "数字车速表"},
        {"Enables the digital vehicle speedometer and selects KM/H or MPH units (persisted).", "启用载具数字车速表并选择 KM/H 或 MPH 单位（自动保存）。"},
        {"Xbox Gamepad Navigation", "Xbox 手柄导航"},
        {"Gamepad Open Combo", "手柄呼出组合键"},
        {"Menu Sound & Haptics", "菜单音效与震动"},
        {"Persist Core Gameplay Toggles", "记住核心开关状态"},
        {"Save Settings Now", "立即保存设置"},
        {"Load Saved Settings", "重新读取已存设置"},
        {"Reset Settings to Defaults", "恢复默认设置"},

        // -----------------------------------------------------------------
        // Vehicle Menu & NEW Handling & Stance Submenu
        // -----------------------------------------------------------------
        {"Handling & Stance", "操控调校与姿态"},
        {"Drift mode, engine power/torque, top speed boost, brake strength/bias, slammed suspension, camber, and track width (1.0.2.1).", "漂移低抓地模式、马力扭矩倍率、极速增强、刹车力度/偏置、绞牙降车身、外倾角与轮距调整（1.0.2.1）。"},
        {"Reset Handling & Stance to Stock", "一键恢复原厂调校与姿态"},
        {"Cleanly restores factory grip, power, top speed, brakes, and captured stock wheel height/camber/track baselines.", "完整恢复原厂抓地力、动力、极速、刹车以及当前载具的原始车高、倾角与轮距基准值。"},
        {"Drift Mode (Low Grip)", "漂移模式（低抓地力）"},
        {"Enables verified 1.0.2.1 SET_VEHICLE_REDUCE_GRIP low-grip physics for smooth tail-out drifting.", "启用 1.0.2.1 原生低抓地物理（SET_VEHICLE_REDUCE_GRIP），轻松起漂拉烟。"},
        {"Power / Torque Multiplier", "马力 / 扭矩倍率"},
        {"Scales engine drive torque via SET_VEHICLE_CHEAT_POWER_INCREASE (0.50x to 5.00x; 1.00x = Stock).", "通过 SET_VEHICLE_CHEAT_POWER_INCREASE 调节引擎扭矩倍率（0.50x–5.00x，1.00x 为原厂）。"},
        {"Top Speed Boost (%)", "极速增强 (%)"},
        {"Adjusts vehicle top speed via MODIFY_VEHICLE_TOP_SPEED (-50% to +100%; 0% = Stock).", "通过 MODIFY_VEHICLE_TOP_SPEED 调整最高车速上限（-50% 至 +100%，0% 为原厂）。"},
        {"Brake Strength", "刹车力度倍率"},
        {"Multiplies braking force while braking (0.50x to 3.00x; 1.00x = Stock).", "刹车时增强或减弱制动力度（0.50x–3.00x，1.00x 为原厂）。"},
        {"Brake Bias (Rear <-> Front)", "刹车偏置（后轮 <-> 前轮）"},
        {"Shifts braking feel between rear-biased drift entry (-1.0) and crisp front-biased stopping (+1.0).", "调节前后刹车分配：负值偏后轮便于入弯起漂，正值偏前轮增强直线制动。"},
        {"Suspension Height (All Wheels)", "整体悬挂高度（四轮联动）"},
        {"Raises or slams both front and rear axles together (-120 mm slammed to +120 mm lifted).", "同步升降前后悬架高度（-120mm 贴地低趴 至 +120mm 升高）。"},
        {"Front Suspension Height", "前轴悬挂高度"},
        {"Adjusts front axle ride height in millimetres (-120 mm slammed to +120 mm lifted).", "单独调节前轮悬架高度（毫米，负值降低车身，正值升高）。"},
        {"Rear Suspension Height", "后轴悬挂高度"},
        {"Adjusts rear axle ride height in millimetres (-120 mm slammed to +120 mm lifted).", "单独调节后轮悬架高度（毫米，负值降低车身，正值升高）。"},
        {"Front Wheel Camber", "前轮外倾角 (Camber)"},
        {"Tilts front wheel tops inward (negative degrees) or outward (positive) on the per-instance 1.0.2.1 wheel rig.", "调节前轮外倾角度（负值为经典外八/内倾姿态，仅影响当前车辆实例）。"},
        {"Rear Wheel Camber", "后轮外倾角 (Camber)"},
        {"Tilts rear wheel tops inward (negative degrees) or outward (positive) on the per-instance 1.0.2.1 wheel rig.", "调节后轮外倾角度（负值为经典外八/内倾姿态，仅影响当前车辆实例）。"},
        {"Front Track Width", "前轴轮距宽度"},
        {"Widens or narrows front axle track spacing in millimetres (-120 mm to +200 mm).", "调节前轮左右轮距增减量（毫米，正值更宽更齐边）。"},
        {"Rear Track Width", "后轴轮距宽度"},
        {"Widens or narrows rear axle track spacing in millimetres (-120 mm to +200 mm).", "调节后轮左右轮距增减量（毫米，正值更宽更齐边）。"},
        {"Preset: Stock", "预设：原厂出厂 (Stock)"},
        {"Preset: Street Drift", "预设：街头漂移 (Street Drift)"},
        {"Preset: Slammed Stance", "预设：低趴姿态 (Slammed Stance)"},
        {"Preset: Track Grip", "预设：赛道抓地 (Track Grip)"},
        {"Preset: Drag Rocket", "预设：直线加速 (Drag Rocket)"},
        {"Preset: Lifted Off-Road", "预设：越野升高 (Lifted Off-Road)"},
        {"Stance Backend Status", "姿态引擎状态"},
        {"Estimated Top Speed", "预估最高车速"},

        // -----------------------------------------------------------------
        // Common Vehicle Menu Actions & Toggles
        // -----------------------------------------------------------------
        {"Full Pit Stop (Repair + Wash + Refuel + Fix Wheels)", "一键整备（修车+洗车+加油+修胎）"},
        {"Flip Vehicle Upright", "翻转扶正载具"},
        {"Flip Upright Now", "立即扶正载具"},
        {"Clone Current Vehicle", "克隆当前载具"},
        {"Super Boost (Launch)", "超级弹射起步"},
        {"Seat Swap (Driver / Passenger)", "切换驾驶 / 副驾座位"},
        {"Quick-Spawn Top Favorite", "一键刷出置顶收藏车"},
        {"Pin / Unpin Current Vehicle to Favorites", "收藏 / 取消收藏当前载具"},
        {"Vehicle Spawner", "载具刷车器"},
        {"Police & Emergency", "警用与应急载具"},
        {"POLICE & EMERGENCY", "警用与应急载具"},
        {"Police, emergency and coast guard vehicles.", "警用、应急及海岸警卫队载具。"},
        {"Service & Buses", "服务载具与巴士"},
        {"SERVICE & BUSES", "服务载具与巴士"},
        {"Buses, shuttles, taxis and other service vehicles.", "巴士、接驳车、出租车及其他服务载具。"},
        {"VEHICLE CLASSES", "载具分类"},
        {"Spawn Options", "刷车选项"},
        {"Mod Parts (1.0.2.1)", "改装件 (1.0.2.1)"},
        {"Sirens, Lights & Appearance", "警笛、灯光与外观"},
        {"Warp Into Nearest Vehicle", "瞬移至最近空闲载具"},
        {"Unlock & Clear Hotwire", "解锁车门并清除搭线"},
        {"Vehicle God Mode", "载具无敌"},
        {"Auto-Repair Vehicle", "自动修复载具"},
        {"Bulletproof Tyres", "防弹轮胎"},
        {"Seatbelt (No Fly Thru Windscreen)", "安全带（防撞飞/防摔车）"},
        {"Prevent Auto-Shuffle to Driver", "禁止自动换至驾驶位"},
        {"Auto-Clean", "自动保持洁净"},
        {"Auto-Flip Upright", "翻车自动扶正"},
        {"Vehicle No Gravity", "载具无重力"},
        {"Repair & Wash Now", "立即维修并清洗"},
        {"Speed Boost Now", "立即向前加速"},
        {"Instant Stop Vehicle", "载具立即刹停"},
        {"Boost Speed Cap", "加速速度上限"},
        {"Horn Boost (Hold E)", "按喇叭加速（按住 E）"},
        {"Rainbow Paint Cycle", "彩虹车漆循环"},
        {"Vehicle Invisibility", "载具隐身"},
        {"Refill Nitrous & Fuel", "加满氮气与燃油"},
        {"Infinite Nitrous", "无限氮气"},
        {"Infinite Fuel", "无限燃油"},
        {"Top Speed Multiplier", "最高车速倍率"},
        {"Engine On / Off", "引擎开关"},
        {"Lock Doors", "锁定车门"},
        {"Open All Doors", "打开全部车门"},
        {"Close All Doors", "关闭全部车门"},
        {"Headlights", "前照灯"},
        {"Headlights Mode", "前照灯模式"},
        {"Hazard Lights", "双闪警示灯"},
        {"Interior Light", "车内阅读灯"},
        {"Interior Dome Light", "车内顶灯"},
        {"Handbrake", "手刹"},
        {"Burnout Mode", "原地烧胎模式"},
        {"Delete Current Vehicle", "删除当前载具"},
        {"Auto-Warp Into Spawned Vehicle", "刷车后自动进入驾驶位"},
        {"Delete Previous Spawned Vehicle", "刷车时删除上一辆载具"},
        {"Spawn Upgraded / Pit-Stopped", "刷车时自动满状态整备"},
        {"Spawn Godmode", "刷出的载具默认无敌"},
        {"Tag Spawned Vehicles on Minimap", "在小地图标记刷出的载具"},
        {"Remove Trackers on Spawn", "刷车自动拆除追踪器"},
        {"Automatically strips anti-theft trackers and clears stolen/alarm state on spawned vehicles.", "刷车后自动拆除防盗追踪器，并清除被盗与警报状态，避免触发通缉。"},
        {"Vehicle disappeared before setup could finish", "载具在初始化完成前消失。"},
        {"Emergency Siren", "紧急警笛开关"},
        {"Mute Siren Audio (Lights Only)", "警笛静音（仅闪烁警灯）"},
        {"High Beams / Fullbeam", "远光灯"},
        {"Left Turn Signal", "左转向灯"},
        {"Right Turn Signal", "右转向灯"},
        {"Exterior Dirt Level", "车身外部污渍"},
        {"Interior Dirt Level", "车内污渍"},
        {"Mud Level", "泥浆附着度"},
        {"Deep Wash (Exterior + Interior)", "深度精洗（车外+车内）"},
        {"Engine Health", "引擎耐久度"},
        {"Unbreakable Lights", "车灯防碎"},
        {"Wheels Can Break Off", "允许车轮脱落"},
        {"Reset Wheel Physics", "重置车轮物理状态"},
        {"Lower Convertible Roof", "放下敞篷车顶"},
        {"Raise Convertible Roof", "升起敞篷车顶"},
        {"Apply Dark Window Tint", "应用深色车窗膜"},
        {"Clear Window Tint", "清除车窗贴膜"},
        {"License Plate", "车牌文字"},
        {"Reset License Plate", "重置车牌"},

        // -----------------------------------------------------------------
        // Self, Wanted, Weapon, Teleport, Camera, World, Misc Controls
        // -----------------------------------------------------------------
        {"Full Player Reset (Heal + Armor + Clear Wanted + Clean)", "玩家一键满状态（满血+满甲+消星+清洁）"},
        {"Heal & Full Armor", "满血满护甲"},
        {"Refill Armor (6-Zone)", "补满六区护甲"},
        {"God Mode", "玩家无敌"},
        {"Infinite Health", "无限生命"},
        {"Bulletproof", "防弹"},
        {"Fireproof", "防火"},
        {"Explosionproof", "防爆"},
        {"Meleeproof", "防近战"},
        {"No Critical Hits", "免疫暴击"},
        {"No Ragdoll", "禁止布娃娃倒地"},
        {"Invisible", "角色隐身"},
        {"No Gravity", "无重力"},
        {"Super Jump", "超级跳跃"},
        {"Fast Run Speed", "奔跑速度倍率"},
        {"Infinite Stamina", "无限体力"},
        {"Infinite Focus", "无限专注力"},
        {"Never Drown", "永不溺水"},
        {"Infinite Breath", "无限水下呼吸"},
        {"Noclip", "穿墙飞行"},
        {"Noclip Speed", "穿墙速度"},
        {"Clean Ped / Clear Blood & Wetness", "清洁角色（清除血迹与水渍）"},
        {"Unstick / Rescue Self", "卡死脱困 / 回到安全地面"},
        {"Protagonist (Jason <-> Lucia)", "主角切换 (Jason <-> Lucia)"},
        {"Switch to Jason", "切换为 Jason"},
        {"Switch to Lucia", "切换为 Lucia"},
        {"Swap to Partner", "切换至搭档"},
        {"Restore Original Protagonist", "恢复原始主角"},
        {"Bodyguards & Companions", "保镖与同伴"},
        {"Carry / Gravity Hold", "隔空抓取 / 重力牵引"},
        {"Scenarios & Emotes", "动作与场景表情"},
        {"Animation Player", "动作与动画播放器"},
        {"ANIMATION PLAYER", "动作与动画播放器"},
        {"Protagonist Core Stats", "主角核心属性"},
        {"PROTAGONIST CORE STATS", "主角核心属性"},
        {"Mission Replay / Stage Launcher", "任务重玩 / 阶段启动器"},
        {"MISSION REPLAY / STAGE LAUNCHER", "任务重玩 / 阶段启动器"},
        {"Cash Bucket", "资金账户"},
        {"Check Cash Balance", "查询当前余额"},
        {"Check All Cash Balances", "查询全部账户余额"},
        {"Never Wanted", "永不通缉"},
        {"Clear Wanted Level Now", "立即清除通缉"},
        {"Set Wanted Level", "设置通缉星级"},
        {"Max Wanted Level", "最大通缉星级"},
        {"Crimes Add No Stars", "犯罪不加星"},
        {"Police Ignore Player", "警察无视玩家"},
        {"Everyone Ignore Player", "所有人无视玩家"},
        {"Acquire / Equip Weapon", "获取 / 装备武器"},
        {"Weapon Loadout Presets", "武器套装预设"},
        {"Refill Current Ammo", "补满当前武器弹药"},
        {"Refill All Ammo", "补满全部武器弹药"},
        {"Infinite Ammo", "无限弹药"},
        {"No Reload / Infinite Clip", "无需换弹 / 无限弹匣"},
        {"Explosive Ammo", "爆炸子弹"},
        {"Fire Ammo", "燃烧子弹"},
        {"One-Hit Kill", "一击必杀"},
        {"Damage Multiplier", "伤害倍率"},
        {"Longarm Carry Limit", "长枪携带上限"},
        {"Remove All Weapons", "移除所有武器"},
        {"Teleport Gun", "传送枪"},
        {"Explosion Gun", "爆炸枪"},
        {"Airstrike Gun", "空袭枪"},
        {"Delete Gun", "删除枪"},
        {"Vehicle Cannon", "载具发射器"},
        {"Launch / Gravity Gun", "击飞 / 重力枪"},
        {"Teleport to Waypoint", "传送到地图标点"},
        {"Undo Last Teleport", "撤销上次传送"},
        {"Teleport Forward (m)", "向前瞬移距离（米）"},
        {"Go Forward Now", "立即向前瞬移"},
        {"Teleport Up (m)", "向上瞬移距离（米）"},
        {"Go Up Now", "立即向上瞬移"},
        {"Teleport to Nearest Road", "传送到最近道路"},
        {"Teleport to Safe Sidewalk", "传送到安全人行道"},
        {"Teleport to Space (4000m)", "传送到高空 (4000米)"},
        {"Saved Bookmarks", "自定义书签"},
        {"Saved Locations", "已存地点"},
        {"Save Current Spot to Bookmarks", "保存当前位置为书签"},
        {"Save Current Position", "保存当前位置"},
        {"Save Current Spot", "保存当前地点"},
        {"Show Bookmark Blips on Minimap", "在小地图显示书签标记"},
        {"Freecam", "自由视角开关"},
        {"Free-Cam / Photo Mode", "自由视角 / 拍照模式"},
        {"Freecam / Photo Mode", "自由视角 / 拍照模式"},
        {"Freecam Speed", "自由视角移动速度"},
        {"Speed Preset", "飞行速度预设"},
        {"Slow", "慢速"},
        {"Normal", "标准"},
        {"Fast", "快速"},
        {"Turbo", "极速"},
        {"Camera Roll", "相机滚转倾斜"},
        {"Reset Roll", "重置滚转角度"},
        {"Freecam FOV", "自由视角视场角 (FOV)"},
        {"Freeze Player in Freecam", "自由视角时冻结角色"},
        {"Freeze World / Pause Clock", "冻结世界 / 暂停时钟"},
        {"Teleport Player to Camera", "将角色传送到相机位置"},
        {"Teleport Player to Freecam", "将角色传送到相机位置"},
        {"Diagnostics", "诊断与性能"},
        {"DIAGNOSTICS", "诊断与性能"},
        {"Plugin Performance", "插件性能分析器"},
        {"PLUGIN PERFORMANCE", "插件性能分析器"},
        {"Reset Peak Stats", "重置峰值统计"},
        {"Compact Perf HUD (FPS + Tick ms)", "精简性能 HUD (FPS + 耗时)"},
        {"Peak performance stats reset", "已重置峰值性能统计"},
        {"Perf HUD ON", "性能 HUD 已开启"},
        {"Perf HUD OFF", "性能 HUD 已关闭"},
        {"RUNTIME SUMMARY", "运行摘要"},
        {"PER-SUBSYSTEM TIMING", "各子系统耗时"},
        {"LUAU & EXTENSIONS BRIDGE", "Luau 与扩展桥接"},
        {"HUD & ACTIONS", "HUD 与操作"},
        {"First-Person Mode", "第一人称模式"},
        {"First-Person View", "第一人称视角"},
        {"First-Person FOV", "第一人称视场角 (FOV)"},
        {"First-Person in Vehicles", "载具内启用第一人称"},
        {"Reset Gameplay Camera", "重置游戏相机"},
        {"Weather", "天气"},
        {"Time", "时间"},
        {"Ocean & Water", "海洋与水体"},
        {"Visual FX / PostFX", "视觉特效 / 后期滤镜"},
        {"Traffic & Population", "交通与人口密度"},
        {"Zones & Pathfind", "区域与导航"},
        {"Freeze Time", "冻结游戏时间"},
        {"Freeze World Time", "冻结世界时间"},
        {"Clock Speed", "时间流逝倍率"},
        {"Time Scale / Slow-Mo", "时间缩放 / 慢动作"},
        {"Slow-Motion Preset", "慢动作预设"},
        {"Blackout / Disable Far Lights", "全城停电 / 关闭远景灯光"},
        {"Traffic Density Multiplier", "交通车流密度"},
        {"Ped Crowd Density Multiplier", "行人人群密度"},
        {"Parked Vehicle Density", "停放车辆密度"},
        {"Scenario Ped Density", "场景行人密度"},
        {"Ghost Town Mode (0x Traffic & Peds)", "空城模式（零车流与行人）"},
        {"Clear Area Around Player (100m)", "清理玩家周围区域 (100米)"},
        {"Clear Ambient Traffic Now", "立即清理环境交通"},
        {"Clear All Ambient Peds Now", "立即清理环境行人"},
        {"Audio & Radio", "音频与电台"},
        {"Live Diagnostics", "实时诊断"},
        {"Next Radio Track", "下一首电台曲目"},
        {"Next Unlocked Vehicle Station", "切换下一载具电台"},
        {"Turn Vehicle Radio Off", "关闭载具电台"},
        {"Hide Game HUD", "隐藏游戏 HUD"},
        {"Hide HUD", "隐藏 HUD"},
        {"Hide Minimap", "隐藏小地图"},
        {"Hide Radar / Minimap", "隐藏雷达 / 小地图"},
        {"Pause Game", "暂停游戏"},
        {"Night Vision", "夜视仪"},
        {"Thermal Vision", "热成像"},
        {"Stop All PostFX", "停止全部画面特效"},
        {"Reset All Visual FX", "重置全部视觉特效"},
        {"Save Current Loadout", "保存当前配置"},
        {"Apply Saved Loadout", "应用已存配置"},
        {"Delete Loadout...", "删除配置..."},
        {"Reload All Active Scripts", "重载全部已启用脚本"},
        {"Refresh List", "刷新列表"},
        {"Create Starter Script", "创建示例脚本"},
        {"Import / Install Example Mod", "导入 / 安装示例模组"},

        // -----------------------------------------------------------------
        // Right Badges & Common Toasts
        // -----------------------------------------------------------------
        {"COMBO", "组合"},
        {"CLONE", "克隆"},
        {"LAUNCH", "弹射"},
        {"SWAP", "切换"},
        {"PIN", "收藏"},
        {"STOCK", "原厂"},
        {"DRIFT", "漂移"},
        {"STANCE", "姿态"},
        {"TRACK", "赛道"},
        {"DRAG", "直线"},
        {"LIFT", "越野"},
        {"RESET", "重置"},
        {"TUNING", "调校"},
        {"Not in a vehicle", "当前未在载具中"},
        {"Handling & stance reset to stock", "载具操控与姿态已恢复原厂"},
        {"Drift Mode ON", "漂移模式已开启"},
        {"Drift Mode OFF", "漂移模式已关闭"},
        {"Locale files reloaded", "已重新加载语言文件"},
        {"Telemetry HUD ON", "实时遥测栏已开启"},
        {"Telemetry HUD OFF", "实时遥测栏已关闭"},
        {"Vehicle repaired & washed", "载具已修复并清洗"},
        {"Vehicle flipped upright", "载具已扶正"},
        {"Vehicle stopped", "载具已刹停"},
        {"Speed boost!", "加速启动！"},
        {"Super Boost launched!", "超级弹射已触发！"},
        {"Engine ON", "引擎已启动"},
        {"Engine OFF", "引擎已熄火"},
        {"Doors locked", "车门已锁定"},
        {"Doors unlocked", "车门已解锁"},
        {"Opened all doors", "已打开全部车门"},
        {"Closed all doors", "已关闭全部车门"},
        {"Nitrous & fuel refilled (100%)", "氮气与燃油已加满 (100%)"},
        {"Vehicle unlocked & hotwire cleared", "载具已解锁并清除搭线"},
        {"Warped into nearest vehicle", "已瞬移至最近载具"},
        {"Local player not ready", "本地玩家尚未就绪"},
        {"Settings saved", "设置已保存"},
        {"Settings loaded", "已加载设置"},
        {"Settings reset to defaults", "设置已恢复默认"},
        {"Ready (1.0.2.1)", "就绪 (1.0.2.1)"},
        {"Offline / Non-1.0.2.1", "离线 / 非 1.0.2.1"},
        {"Applied", "已应用"},
        {"Synced", "已同步"},
        {"Unsupported Build", "当前版本不支持"},
        {"4-Wheel Vehicles Only", "仅支持四轮载具"},
        {"Native Lowered Mode Active", "原生降底盘模式启用中"},
        {"Wheel State Changed", "车轮状态已变更"},
        {"Write Failed", "写入失败"},
    };
    return kTable;
}

bool starts_with(std::string_view s, std::string_view prefix) noexcept {
    return s.size() >= prefix.size() && s.substr(0u, prefix.size()) == prefix;
}

bool ends_with(std::string_view s, std::string_view suffix) noexcept {
    return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}

// Handles dynamic counter / parameterized UI strings in zh-CN cleanly without
// needing thousands of hard-coded number combinations.
std::string translate_zh_cn_dynamic(std::string_view key) {
    // Strip trailing "(N)" counter, translate stem, re-attach "(N)".
    const std::size_t lparen = key.rfind(" (");
    if (lparen != std::string_view::npos && lparen > 1u && key.back() == ')') {
        const std::string_view stem = key.substr(0u, lparen);
        const std::string_view suffix = key.substr(lparen);
        const auto& tbl = builtin_zh_cn_table();
        if (const auto it = tbl.find(stem); it != tbl.end()) {
            return std::string(it->second) + std::string(suffix);
        }
        static constexpr std::array<std::pair<std::string_view, std::string_view>, 22> kStemMap = {{
            {"Recently Spawned Vehicles", "最近生成的载具"},
            {"RECENTLY SPAWNED", "最近生成"},
            {"VEHICLE SPAWNER", "载具刷车器"},
            {"Favorite Vehicles", "收藏载具"},
            {"Manage Favorites", "管理收藏"},
            {"Manage Spawned Objects", "管理已生成物体"},
            {"Custom Vehicle Presets", "自定义载具预设"},
            {"SAVED BOOKMARKS", "自定义书签"},
            {"SAVED LOCATIONS", "已存地点"},
            {"LOADOUT PRESETS", "配置预设"},
            {"LUAU SCRIPTS", "Luau 脚本"},
            {"SPAWNED OBJECTS", "已生成物体"},
            {"NEARBY NPCS", "附近 NPC"},
            {"BODYGUARDS", "保镖"},
            {"LEONIDA LANDMARKS", "莱昂尼达地标"},
            {"SCENARIOS & EMOTES", "动作与场景表情"},
            {"ALL WORLD POIS", "全部世界地标"},
            {"ALL PEDS", "全部行人"},
            {"ALL WARDROBE ITEMS", "全部衣柜物品"},
            {"DELETE BOOKMARK", "删除书签"},
            {"DELETE LOADOUT", "删除配置"},
            {"EXAMPLE LUAU MODS", "示例 Luau 模组"},
        }};
        for (const auto& [en_stem, zh_stem] : kStemMap) {
            if (stem == en_stem) {
                return std::string(zh_stem) + std::string(suffix);
            }
        }
    }

    // Dynamic "N menu" / "N menus" / "N item" / "N items" badges.
    if (ends_with(key, " menus")) {
        return std::string(key.substr(0u, key.size() - 6u)) + " 个菜单";
    }
    if (ends_with(key, " menu")) {
        return std::string(key.substr(0u, key.size() - 5u)) + " 个菜单";
    }
    if (ends_with(key, " items")) {
        return std::string(key.substr(0u, key.size() - 6u)) + " 项";
    }
    if (ends_with(key, " item")) {
        return std::string(key.substr(0u, key.size() - 5u)) + " 项";
    }

    // Dynamic prefix patterns.
    if (starts_with(key, "Language: ")) {
        return "界面语言: " + std::string(key.substr(10u));
    }
    if (starts_with(key, "Applied handling preset: ")) {
        const std::string_view name = key.substr(25u);
        const auto& tbl = builtin_zh_cn_table();
        const std::string preset_key = "Preset: " + std::string(name);
        if (const auto it = tbl.find(preset_key); it != tbl.end()) {
            return "已应用调校预设: " + std::string(it->second);
        }
        return "已应用调校预设: " + std::string(name);
    }
    if (starts_with(key, "Light Group: ")) {
        return "灯光分组: " + std::string(key.substr(13u));
    }
    if (starts_with(key, "Paint: ")) {
        return "车漆: " + std::string(key.substr(7u));
    }
    if (starts_with(key, "Set Plate: ")) {
        return "设置车牌: " + std::string(key.substr(11u));
    }
    if (starts_with(key, "Install ")) {
        return "安装 " + std::string(key.substr(8u));
    }
    if (starts_with(key, "Remove ")) {
        return "卸载 " + std::string(key.substr(7u));
    }
    if (starts_with(key, "Delete: ")) {
        return "删除: " + std::string(key.substr(8u));
    }
    if (starts_with(key, "Reload ")) {
        return "重载 " + std::string(key.substr(7u));
    }
    if (starts_with(key, "Spawn all ") && key.find("verified GTA VI 1.0.2.1 vehicles") != std::string_view::npos) {
        return "浏览并刷出全部已验证 GTA VI 1.0.2.1 载具分类。";
    }
    if (key == "Instant 1-click respawn for your last 10 spawned vehicles.") {
        return "一键重新刷出最近生成的 10 辆载具。";
    }
    if (key == "Configure auto-warp, pit-stop upgrades, unlock, cleanup, and spawn godmode.") {
        return "配置刷车后自动进车、满状态整备、自动解锁、清理旧车与刷车无敌。";
    }
    if (key == "Install or remove binary-verified 1.0.2.1 nitrous boost and vehicle tracker mod items.") {
        return "安装或卸载 1.0.2.1 已验证氮气加速与载具追踪器改装件。";
    }
    if (key == "Verified 1.0.2.1 sirens, fullbeam/all lights, dirt & interior sliders, engine health, nitrous, plate.") {
        return "警笛、远光/全部灯光、车身污渍、引擎耐久、氮气与自定义车牌。";
    }

    return {};
}

constexpr std::size_t kMinPrefixStem = 4u;
constexpr std::string_view kFullwidthColon = "：";
constexpr std::string_view kPrefixBoundaries = ": ('\"";

bool uses_fullwidth_colon(std::string_view code) noexcept {
    return code == "zh-CN" || code == "zh-TW" || code == "ja-JP";
}

bool space_split_is_safe(std::string_view rest) noexcept {
    if (rest.size() < 2u) {
        return false;
    }
    const char next = rest[1];
    return (next != ' ' && kPrefixBoundaries.find(next) != std::string_view::npos) ||
           std::isdigit(static_cast<unsigned char>(next)) != 0;
}

// Find the longest translated prefix of a label assembled with a runtime value.
template <typename LookupFn>
std::string translate_by_prefix(std::string_view key, bool fullwidth_colon, const LookupFn& lookup) {
    for (std::size_t cut = key.find_last_of(kPrefixBoundaries);
         cut != std::string_view::npos && cut >= kMinPrefixStem;
         cut = key.find_last_of(kPrefixBoundaries, cut - 1u)) {
        const auto stem_end = key.find_last_not_of(kPrefixBoundaries, cut - 1u);
        if (stem_end == std::string_view::npos || stem_end + 1u < kMinPrefixStem) {
            break;
        }
        const std::string_view rest = key.substr(cut);
        const char separator = rest.front();
        // Keep punctuation from entries such as "FILTER: " and "Owned: '".
        if (cut + 1u < key.size()) {
            if (const auto head = lookup(key.substr(0u, cut + 1u)); !head.empty()) {
                return std::string(head).append(rest.substr(1u));
            }
        }
        // A bare space in prose is insufficient evidence of an appended value.
        if (separator == ' ' && !space_split_is_safe(rest)) {
            continue;
        }
        const auto head = lookup(key.substr(0u, cut));
        if (head.empty()) {
            continue;
        }
        if (separator == ':' && fullwidth_colon) {
            const std::size_t value_start = rest.size() > 1u && rest[1] == ' ' ? 2u : 1u;
            return std::string(head).append(kFullwidthColon).append(rest.substr(value_start));
        }
        return std::string(head).append(rest);
    }
    return {};
}

} // namespace

bool decode_utf8_codepoint(std::string_view text,
                           std::size_t& pos,
                           std::uint32_t& out_cp) noexcept {
    if (pos >= text.size()) {
        return false;
    }
    const unsigned char b0 = static_cast<unsigned char>(text[pos]);
    if (b0 < 0x80u) {
        out_cp = b0;
        ++pos;
        return true;
    }
    if ((b0 & 0xE0u) == 0xC0u) {
        if (pos + 1u >= text.size()) return false;
        const unsigned char b1 = static_cast<unsigned char>(text[pos + 1u]);
        if ((b1 & 0xC0u) != 0x80u) return false;
        const std::uint32_t cp = (static_cast<std::uint32_t>(b0 & 0x1Fu) << 6u) |
                                 static_cast<std::uint32_t>(b1 & 0x3Fu);
        if (cp < 0x80u) return false; // overlong
        out_cp = cp;
        pos += 2u;
        return true;
    }
    if ((b0 & 0xF0u) == 0xE0u) {
        if (pos + 2u >= text.size()) return false;
        const unsigned char b1 = static_cast<unsigned char>(text[pos + 1u]);
        const unsigned char b2 = static_cast<unsigned char>(text[pos + 2u]);
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return false;
        const std::uint32_t cp = (static_cast<std::uint32_t>(b0 & 0x0Fu) << 12u) |
                                 (static_cast<std::uint32_t>(b1 & 0x3Fu) << 6u) |
                                 static_cast<std::uint32_t>(b2 & 0x3Fu);
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
        out_cp = cp;
        pos += 3u;
        return true;
    }
    if ((b0 & 0xF8u) == 0xF0u) {
        if (pos + 3u >= text.size()) return false;
        const unsigned char b1 = static_cast<unsigned char>(text[pos + 1u]);
        const unsigned char b2 = static_cast<unsigned char>(text[pos + 2u]);
        const unsigned char b3 = static_cast<unsigned char>(text[pos + 3u]);
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return false;
        const std::uint32_t cp = (static_cast<std::uint32_t>(b0 & 0x07u) << 18u) |
                                 (static_cast<std::uint32_t>(b1 & 0x3Fu) << 12u) |
                                 (static_cast<std::uint32_t>(b2 & 0x3Fu) << 6u) |
                                 static_cast<std::uint32_t>(b3 & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) return false;
        out_cp = cp;
        pos += 4u;
        return true;
    }
    return false;
}

bool is_valid_utf8(std::string_view text) noexcept {
    std::size_t pos = 0u;
    std::uint32_t cp = 0u;
    while (pos < text.size()) {
        if (!decode_utf8_codepoint(text, pos, cp)) {
            return false;
        }
    }
    return true;
}

bool string_contains_non_ascii(std::string_view text) noexcept {
    for (unsigned char c : text) {
        if (c >= 0x80u) {
            return true;
        }
    }
    return false;
}

bool is_cjk_codepoint(std::uint32_t cp) noexcept {
    return (cp >= 0x2E80u && cp <= 0x9FFFu) ||
           (cp >= 0xF900u && cp <= 0xFAFFu) ||
           (cp >= 0xFE30u && cp <= 0xFE4Fu) ||
           (cp >= 0xFF00u && cp <= 0xFFEFu) ||
           (cp >= 0xAC00u && cp <= 0xD7AFu) ||
           (cp >= 0x20000u && cp <= 0x2FA1Fu);
}

bool string_contains_cjk(std::string_view text) noexcept {
    std::size_t pos = 0u;
    std::uint32_t cp = 0u;
    while (pos < text.size()) {
        if (!decode_utf8_codepoint(text, pos, cp)) {
            ++pos;
            continue;
        }
        if (is_cjk_codepoint(cp)) {
            return true;
        }
    }
    return false;
}

void append_utf8_codepoint(std::string& out, std::uint32_t cp) {
    if (cp < 0x80u) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800u) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6u)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

std::filesystem::path resolve_default_locales_dir() {
#ifdef _WIN32
    const auto mod_dir = query_self_module_dir();
    if (!mod_dir.empty()) {
        return mod_dir / L"locales";
    }
#endif
    std::error_code ec;
    return std::filesystem::current_path(ec) / "locales";
}

bool parse_locale_json(std::string_view raw,
                       std::unordered_map<std::string, std::string>& out_strings,
                       std::string& out_display_name) {
    out_strings.clear();
    out_display_name.clear();

    // Strip optional UTF-8 BOM.
    if (raw.size() >= 3u &&
        static_cast<unsigned char>(raw[0]) == 0xEFu &&
        static_cast<unsigned char>(raw[1]) == 0xBBu &&
        static_cast<unsigned char>(raw[2]) == 0xBFu) {
        raw.remove_prefix(3u);
    }

    std::size_t pos = 0u;
    skip_ws(raw, pos);
    if (pos >= raw.size() || raw[pos] != '{') {
        return false;
    }
    ++pos;

    std::unordered_map<std::string, std::string> parsed;
    std::string display_name;
    bool first = true;

    for (;;) {
        skip_ws(raw, pos);
        if (pos >= raw.size()) {
            return false;
        }
        if (raw[pos] == '}') {
            ++pos;
            break;
        }
        if (!first) {
            if (raw[pos] != ',') {
                return false;
            }
            ++pos;
            skip_ws(raw, pos);
            if (pos < raw.size() && raw[pos] == '}') {
                // Allow trailing comma gracefully.
                ++pos;
                break;
            }
        }
        first = false;

        std::string key;
        if (!parse_json_utf8_string(raw, pos, key)) {
            return false;
        }
        skip_ws(raw, pos);
        if (pos >= raw.size() || raw[pos] != ':') {
            return false;
        }
        ++pos;
        skip_ws(raw, pos);
        if (pos >= raw.size()) {
            return false;
        }

        if (key == "_meta" && raw[pos] == '{') {
            // Optional metadata block: { "name": "Français" }
            ++pos;
            bool meta_first = true;
            for (;;) {
                skip_ws(raw, pos);
                if (pos >= raw.size()) return false;
                if (raw[pos] == '}') { ++pos; break; }
                if (!meta_first) {
                    if (raw[pos] != ',') return false;
                    ++pos;
                    skip_ws(raw, pos);
                }
                meta_first = false;
                std::string mk;
                if (!parse_json_utf8_string(raw, pos, mk)) return false;
                skip_ws(raw, pos);
                if (pos >= raw.size() || raw[pos] != ':') return false;
                ++pos;
                skip_ws(raw, pos);
                if (pos < raw.size() && raw[pos] == '"') {
                    std::string mv;
                    if (!parse_json_utf8_string(raw, pos, mv)) return false;
                    if (mk == "name" && !mv.empty()) {
                        display_name = std::move(mv);
                    }
                } else {
                    if (!skip_json_value(raw, pos)) return false;
                }
            }
            continue;
        }

        if (raw[pos] == '"') {
            std::string val;
            if (!parse_json_utf8_string(raw, pos, val)) {
                return false;
            }
            if (key == "_name") {
                if (!val.empty()) {
                    display_name = std::move(val);
                }
            } else if (!key.empty() && !val.empty() && parsed.size() < kMaxLocaleEntries) {
                parsed[std::move(key)] = std::move(val);
            }
        } else {
            if (!skip_json_value(raw, pos)) {
                return false;
            }
        }
    }

    skip_ws(raw, pos);
    if (pos != raw.size()) {
        return false;
    }

    out_strings = std::move(parsed);
    out_display_name = std::move(display_name);
    return true;
}

MenuI18n::MenuI18n() : locales_dir_(resolve_default_locales_dir()) {
    refresh_locales();
}

MenuI18n::MenuI18n(std::filesystem::path locales_dir)
    : locales_dir_(std::move(locales_dir)) {
    refresh_locales();
}

void MenuI18n::set_locales_dir(std::filesystem::path locales_dir) {
    std::lock_guard<std::mutex> lk(mutex_);
    locales_dir_ = std::move(locales_dir);
    refresh_locales_locked();
}

std::filesystem::path MenuI18n::locales_dir() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return locales_dir_;
}

void MenuI18n::refresh_locales() {
    std::lock_guard<std::mutex> lk(mutex_);
    refresh_locales_locked();
}

void MenuI18n::refresh_locales_locked() {
    overrides_.clear();
    if (ensure_locales_dir(locales_dir_)) {
        std::error_code ec;
        for (auto entry = std::filesystem::directory_iterator(locales_dir_, ec);
             !ec && entry != std::filesystem::directory_iterator();
             entry.increment(ec)) {
            const auto& p = entry->path();
            std::string ext = p.extension().string();
            for (char& c : ext) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            if (ext != ".json" || !is_safe_locale_file(p)) {
                continue;
            }
            const std::string raw_stem = p.stem().string();
            const std::string code = sanitize_language_code(raw_stem);
            if (code.empty()) {
                continue;
            }
            std::ifstream ifs(p, std::ios::binary);
            if (!ifs) {
                continue;
            }
            std::ostringstream ss;
            ss << ifs.rdbuf();
            std::unordered_map<std::string, std::string> strings;
            std::string display_name;
            if (!parse_locale_json(ss.str(), strings, display_name)) {
                continue;
            }
            if (display_name.empty()) {
                display_name = default_display_name_for_code(code);
            }
            overrides_[code] = LoadedOverride{code, std::move(display_name), std::move(strings)};
        }
    }

    // If active language was an external file that disappeared, fall back to "en".
    if (active_language_ != "en" && active_language_ != "zh-CN" &&
        overrides_.find(active_language_) == overrides_.end()) {
        active_language_ = "en";
    }
    ++revision_;
}

bool MenuI18n::set_language(std::string_view code) {
    const std::string clean = sanitize_language_code(code);
    std::lock_guard<std::mutex> lk(mutex_);
    const bool known = (clean == "en") || (clean == "zh-CN") ||
                       (overrides_.find(clean) != overrides_.end());
    const std::string next = known ? clean : std::string("en");
    if (active_language_ != next) {
        active_language_ = next;
        ++revision_;
    }
    return known;
}

std::string MenuI18n::language() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return active_language_;
}

std::string MenuI18n::language_display_name(std::string_view code) const {
    const std::string clean = sanitize_language_code(code);
    std::lock_guard<std::mutex> lk(mutex_);
    if (const auto it = overrides_.find(clean); it != overrides_.end() && !it->second.display_name.empty()) {
        return it->second.display_name;
    }
    return default_display_name_for_code(clean);
}

std::vector<LocaleDescriptor> MenuI18n::available_locales() const {
    std::lock_guard<std::mutex> lk(mutex_);
    std::vector<LocaleDescriptor> out;
    out.push_back(LocaleDescriptor{
        "en",
        overrides_.count("en") ? overrides_.at("en").display_name : std::string("English"),
        true,
        overrides_.count("en") > 0u,
    });
    out.push_back(LocaleDescriptor{
        "zh-CN",
        overrides_.count("zh-CN") ? overrides_.at("zh-CN").display_name : std::string("简体中文"),
        true,
        overrides_.count("zh-CN") > 0u,
    });

    std::vector<std::string> extra_codes;
    for (const auto& [code, ov] : overrides_) {
        if (code != "en" && code != "zh-CN") {
            extra_codes.push_back(code);
        }
    }
    std::sort(extra_codes.begin(), extra_codes.end());
    for (const auto& code : extra_codes) {
        const auto& ov = overrides_.at(code);
        out.push_back(LocaleDescriptor{code, ov.display_name, false, true});
    }
    return out;
}

bool MenuI18n::active_language_needs_cjk() const {
    std::lock_guard<std::mutex> lk(mutex_);
    if (active_language_ == "zh-CN" || active_language_ == "zh-TW" ||
        active_language_ == "ja" || active_language_ == "ko") {
        return true;
    }
    if (const auto it = overrides_.find(active_language_); it != overrides_.end()) {
        if (string_contains_non_ascii(it->second.display_name)) {
            return true;
        }
        for (const auto& [k, v] : it->second.strings) {
            (void)k;
            if (string_contains_non_ascii(v)) {
                return true;
            }
        }
    }
    return false;
}

std::string MenuI18n::translate_locked(const std::string& code, std::string_view key) const {
    if (key.empty()) {
        return {};
    }
    const bool fullwidth_colon = uses_fullwidth_colon(code);
    if (const auto ov_it = overrides_.find(code); ov_it != overrides_.end()) {
        const auto& strings = ov_it->second.strings;
        const auto lookup_override = [&strings](std::string_view text) -> std::string_view {
            const auto it = strings.find(std::string(text));
            return it == strings.end() ? std::string_view{} : std::string_view(it->second);
        };
        if (const auto exact = lookup_override(key); !exact.empty()) {
            return std::string(exact);
        }
        if (auto prefixed = translate_by_prefix(key, fullwidth_colon, lookup_override); !prefixed.empty()) {
            return prefixed;
        }
    }
    if (code == "zh-CN") {
        const auto& tbl = builtin_zh_cn_table();
        const auto lookup_builtin = [&tbl](std::string_view text) -> std::string_view {
            const auto it = tbl.find(text);
            return it == tbl.end() ? std::string_view{} : it->second;
        };
        if (const auto exact = lookup_builtin(key); !exact.empty()) {
            return std::string(exact);
        }
        if (auto dynamic = translate_zh_cn_dynamic(key); !dynamic.empty()) {
            return dynamic;
        }
        if (auto prefixed = translate_by_prefix(key, fullwidth_colon, lookup_builtin); !prefixed.empty()) {
            return prefixed;
        }
    }
    return std::string(key);
}

std::string MenuI18n::translate(std::string_view key) const {
    std::lock_guard<std::mutex> lk(mutex_);
    return translate_locked(active_language_, key);
}

std::string MenuI18n::translate_in(std::string_view code, std::string_view key) const {
    const std::string clean = sanitize_language_code(code);
    std::lock_guard<std::mutex> lk(mutex_);
    return translate_locked(clean, key);
}

std::string MenuI18n::collect_active_utf8_corpus() const {
    std::lock_guard<std::mutex> lk(mutex_);
    std::string corpus;
    corpus.reserve(8192u);
    // Always include built-in & community language names so Settings > Language renders
    // CJK, Latin-Extended, and Cyrillic names crisply even while the UI is set to English.
    corpus += "English 简体中文 Español Português (BR) Deutsch Français Русский ";
    if (uses_fullwidth_colon(active_language_)) {
        corpus += kFullwidthColon;
    }
    for (const auto& [code, ov] : overrides_) {
        (void)code;
        corpus += ov.display_name;
        corpus.push_back(' ');
    }
    if (active_language_ == "zh-CN") {
        for (const auto& [k, v] : builtin_zh_cn_table()) {
            (void)k;
            corpus += v;
        }
        // Dynamic pattern glyphs used in translate_zh_cn_dynamic
        corpus += "最近生成的载具刷车器收藏管理已生成物体自定义预设书签已存地点配置脚本附近保镖莱昂尼达地标动作场景表情全部世界行人衣柜物品删除示例模组个菜单项界面语言已应用调校灯光分组车漆设置车牌安装卸载重载浏览并出分类一键重新辆满状态整备自动进清理旧无敌氮气加速追踪器改装件警笛远光污渍引擎耐久";
    }
    if (const auto ov_it = overrides_.find(active_language_); ov_it != overrides_.end()) {
        for (const auto& [k, v] : ov_it->second.strings) {
            (void)k;
            corpus += v;
        }
    }
    return corpus;
}

std::uint64_t MenuI18n::revision() const noexcept {
    std::lock_guard<std::mutex> lk(mutex_);
    return revision_;
}

MenuI18n& global_menu_i18n() {
    static MenuI18n instance;
    return instance;
}

} // namespace vise_menu
