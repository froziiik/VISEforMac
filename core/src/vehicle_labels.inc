// Optional 1.0.2.1 literal dictionary. Loaded once on the title script thread.
// Keep the hook, native literals and immutable strings for the process lifetime.
namespace vehicle_labels {
using Entry = vise::core::TextEntry;
using Lookup = decltype(vise::core::TextLabelsGame::find_entry);
struct Row {
    uint32_t key = 0;
    Entry literal{};
    std::string words;
};
struct Dictionary {
    vise::core::InlineHook hook;
    std::atomic<void*> original{};
    std::vector<Row> rows;
};
static Dictionary* active = nullptr;
static Entry* resolve(uint64_t* selector, uint32_t key, bool hashed, void* context) {
    if (active == nullptr) return nullptr;
    auto& d = *active;
    auto original = reinterpret_cast<Lookup>(d.original.load(std::memory_order_acquire));
    if (original == nullptr) return nullptr;
    auto* entry = original(selector, key, hashed, context);
    if (entry) return entry;
    auto it = std::lower_bound(d.rows.begin(), d.rows.end(), key,
        [](const Row& row, uint32_t value) { return row.key < value; });
    return it != d.rows.end() && it->key == key ? &it->literal : nullptr;
}
static uint32_t hash(std::string_view input) {
    uint32_t h = 0;
    for (unsigned char c : input) {
        h += c;
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    return h + (h << 15);
}
static void start(vise::core::TextLabelsNative& state) {
    static std::atomic_bool once{false};
    if (!state.thread_ready || !state.thread_ready() || once.exchange(true)) return;
    wchar_t file[32768]{};
    const DWORD len = GetEnvironmentVariableW(L"VISE_VEHICLE_LABELS", file, 32768);
    if (len == 0u || len >= 32768u) return;
    const auto& g = state.game;
    if (g.find_entry == nullptr || g.get_words == nullptr || g.lock == nullptr || g.unlock == nullptr) {
        return;
    }
    const auto base = reinterpret_cast<uintptr_t>(g.find_entry) - 0x37580d0u;
    if (reinterpret_cast<uintptr_t>(g.get_words) != base + 0x3756770u ||
        reinterpret_cast<uintptr_t>(g.lock) != base + 0x4b40u ||
        reinterpret_cast<uintptr_t>(g.unlock) != base + 0x4d9dab0u) {
        return;
    }
    constexpr uint8_t ctor[] = {
        0x48, 0x89, 0xc8, 0x48, 0x8d, 0x15, 0xd6, 0xad, 0xbb, 0x00, 0x48, 0x89, 0x10,
        0x48, 0xc7, 0x40, 0x08, 0, 0, 0, 0, 0xc3};
    auto construct = reinterpret_cast<Entry* (*)(Entry*)>(base + 0x5946c40u);
    if (std::memcmp(reinterpret_cast<void*>(construct), ctor, sizeof ctor) != 0) return;
    std::ifstream input{std::filesystem::path(file), std::ios::binary};
    auto d = std::make_unique<Dictionary>();
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto sep = line.find('\t');
        if (sep == std::string::npos || sep > 64u || d->rows.size() >= 512u) return;
        const auto label = line.substr(0, sep);
        if (!(label.starts_with("vsdk_name_") || label.starts_with("vsdk_make_")) ||
            label.find_first_not_of("abcdefghijklmnopqrstuvwxyz_0123456789") != std::string::npos) {
            return;
        }
        const auto words = line.substr(sep + 1);
        if (words.empty() || words.size() > 255u ||
            std::any_of(words.begin(), words.end(),
                        [](unsigned char ch) { return ch < 32u || ch == 127u || ch == '~'; }) ||
            !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, words.data(),
                                 static_cast<int>(words.size()), nullptr, 0)) {
            return;
        }
        Row row;
        row.key = hash(label);
        row.words = words;
        d->rows.push_back(std::move(row));
    }
    if (!input.eof() || d->rows.empty()) return;
    std::sort(d->rows.begin(), d->rows.end(), [](const Row& a, const Row& b) { return a.key < b.key; });
    uint32_t previous = 0;
    for (auto& row : d->rows) {
        if (row.key == previous || construct(&row.literal) != &row.literal ||
            row.literal.vtable == nullptr || row.literal.vtable[1] != g.get_words) {
            return;
        }
        row.literal.words = row.words.c_str();
        previous = row.key;
    }
    if (!pin_vise_core()) return;
    constexpr uint8_t prologue[] = {
        0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xec, 0x78};
    std::string error;
    g.lock(g.text_lock);
    struct Unlock {
        const vise::core::TextLabelsGame& g;
        ~Unlock() { g.unlock(g.text_lock); }
    } unlock{g};
    struct ActiveGuard {
        bool commit = false;
        ~ActiveGuard() {
            if (!commit) active = nullptr;
        }
    } guard;
    active = d.get();
    if (!d->hook.install(reinterpret_cast<void*>(g.find_entry), reinterpret_cast<void*>(&resolve),
                         prologue, sizeof prologue, &error, &d->original)) {
        std::fprintf(stderr, "VISE_LABELS refused %s\n", error.c_str());
        return;
    }
    guard.commit = true;
    (void)d.release();
    std::fprintf(stderr, "VISE_LABELS active=%llu\n",
                 static_cast<unsigned long long>(active->rows.size()));
}
}
