#include "directory_watch.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <system_error>
#include <utility>

#if !defined(_WIN32)
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace vise::luau {

namespace {
constexpr double poll_seconds = 0.25;
constexpr std::size_t min_directory_limit = 64;

std::filesystem::path normalize_watch_directory(std::filesystem::path dir)
{
    if (dir.empty())
        return dir;
    dir = dir.lexically_normal();
    while (!dir.has_filename() && dir.has_relative_path()) {
        std::filesystem::path parent = dir.parent_path();
        if (parent == dir)
            break;
        dir = std::move(parent);
    }
    return dir;
}
}

DirectoryWatch::DirectoryWatch(std::filesystem::path directory, std::size_t max_scripts,
                               std::size_t max_source_bytes)
    : directory_(normalize_watch_directory(std::move(directory))),
      max_scripts_(std::clamp(max_scripts, min_max_scripts, upper_max_scripts)),
      max_source_bytes_(
          std::clamp(max_source_bytes, min_max_source_bytes, upper_max_source_bytes))
{
}

const DirectoryWatch::Names& DirectoryWatch::oversized() const noexcept
{
    static const Names none;
    return observed_ ? observed_->oversized : none;
}

std::size_t DirectoryWatch::entry_limit() const noexcept
{
    return std::max(min_directory_limit, max_scripts_ * 4u);
}

std::optional<DirectoryWatch::Snapshot> DirectoryWatch::read_snapshot(bool force_reload)
{
    last_content_reads_ = 0;
    unavailable_ = Unavailable::unreadable;
    std::error_code error;
    if (!std::filesystem::is_directory(std::filesystem::symlink_status(directory_, error)) || error)
        return std::nullopt;

    std::filesystem::directory_iterator it(directory_, error), end;
    if (error)
        return std::nullopt;
    Snapshot snapshot;
    Sources& sources = snapshot.sources;
    std::size_t scanned = 0;
    std::size_t loadable = 0;
    const std::size_t directory_limit = entry_limit();
    auto& contents = read_buffer_;
    std::map<std::u8string, CachedFile> next_cache;
    // Kept until the scan finishes so a mid-loop failure does not publish a partial cache.
    auto publish = [&](CachedFile entry, const std::u8string& name) {
        if (entry.oversized) {
            entry.content.clear();
            snapshot.oversized.insert(name);
            next_cache.insert_or_assign(name, std::move(entry));
            return;
        }
        if (++loadable > max_scripts_) {
            next_cache.insert_or_assign(name, std::move(entry));
            return;
        }
        sources.emplace(name, entry.content);
        next_cache.insert_or_assign(name, std::move(entry));
    };
    for (; !error && it != end; it.increment(error)) {
        if (++scanned > directory_limit) {
            unavailable_ = Unavailable::too_many_entries;
            return std::nullopt;
        }
        const auto& path = it->path();
        if (path.extension() != ".luau")
            continue;
        const std::u8string name = path.filename().u8string();
        // A package owns this name: the flat copy neither loads nor takes a slot.
        if (shadowed_.contains(flat_shadow_key(name)))
            continue;

        const auto status = it->symlink_status(error);
        if (error)
            return std::nullopt;
        if (!std::filesystem::is_regular_file(status))
            continue;
        std::error_code size_ec;
        std::error_code time_ec;
        // directory_entry already has both from FindNextFileW / the cached stat.
        const auto file_size = it->file_size(size_ec);
        const auto mtime = it->last_write_time(time_ec);
        const bool have_meta = !size_ec && !time_ec;
        if (have_meta && !force_reload) {
            const auto cached = cache_.find(name);
            if (cached != cache_.end() && cached->second.file_size == file_size &&
                cached->second.last_write_time == mtime && !metadata_within_grace(mtime)) {
                publish(cached->second, name);
                continue;
            }
        }

        // Reuse the bounded buffer across polls. Empty folders never need it.
        if (contents.empty())
            contents.resize(max_source_bytes_ + 1u);
        ++last_content_reads_;

        bool oversized = false;
        std::string bytes;
#if !defined(_WIN32)
        const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            if (errno == ELOOP)
                continue;
            return std::nullopt;
        }
        struct stat st{};
        if (::fstat(fd, &st) != 0) {
            ::close(fd);
            return std::nullopt;
        }
        if (!S_ISREG(st.st_mode)) {
            ::close(fd);
            continue;
        }
        std::size_t total_read = 0u;
        bool read_ok = true;
        while (total_read < contents.size()) {
            const ssize_t n =
                ::read(fd, contents.data() + total_read, contents.size() - total_read);
            if (n > 0) {
                total_read += static_cast<std::size_t>(n);
            } else if (n == 0) {
                break;
            } else if (errno == EINTR) {
                continue;
            } else {
                read_ok = false;
                break;
            }
        }
        ::close(fd);
        if (!read_ok)
            return std::nullopt;
        if (total_read > max_source_bytes_)
            oversized = true;
        else
            bytes.assign(contents.data(), total_read);
#else
        std::ifstream file(path, std::ios::binary);
        if (!file.is_open())
            return std::nullopt;
        file.read(contents.data(), static_cast<std::streamsize>(contents.size()));
        if (file.bad())
            return std::nullopt;
        if (!file.eof() || file.gcount() > static_cast<std::streamsize>(max_source_bytes_)) {
            oversized = true;
        } else {
            bytes.assign(contents.data(), static_cast<std::size_t>(file.gcount()));
        }
#endif
        CachedFile fresh;
        if (have_meta) {
            fresh.file_size = file_size;
            fresh.last_write_time = mtime;
            fresh.oversized = oversized;
            if (!oversized)
                fresh.content = std::move(bytes);
            publish(std::move(fresh), name);
            continue;
        }
        if (oversized) {
            snapshot.oversized.insert(name);
            continue;
        }
        // Keep counting past the limit so the log can say how many scripts the folder has.
        if (++loadable > max_scripts_)
            continue;
        sources.emplace(name, std::move(bytes));
    }
    if (error)
        return std::nullopt;
    // Names absent from this scan were deleted. Swap drops them.
    cache_ = std::move(next_cache);
    if (loadable > max_scripts_) {
        unavailable_ = Unavailable::too_many_scripts;
        scripts_found_ = loadable;
        return std::nullopt;
    }
    unavailable_ = Unavailable::no;
    return snapshot;
}

const DirectoryWatch::Sources* DirectoryWatch::poll(double seconds, bool include_unchanged,
                                                   bool force_reload)
{
    if (std::isfinite(seconds) && seconds > 0)
        until_poll_ -= seconds;
    if (until_poll_ > 0)
        return nullptr;
    until_poll_ = poll_seconds;

    auto next = read_snapshot(force_reload);
    if (!next) {
        observed_.reset();
        pending_ = false;
        return nullptr;
    }
    if (!observed_ || *observed_ != *next) {
        observed_ = std::move(next);
        pending_ = true;
        return nullptr;
    }
    if (!std::exchange(pending_, false) && !include_unchanged)
        return nullptr;

    return &observed_->sources;
}

} // namespace vise::luau
