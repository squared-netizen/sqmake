// SPDX-License-Identifier: MIT
//
// sqmake.files: what each file holds (docs/spec.md §2.2).
//
// A build goes by contents, not times: a file saved again with the same
// text has not changed. Hashing every file each time would be slow, so a
// file's sum is kept with its time and size, and read again only when one
// of those differs. A file written within a clock tick of being hashed
// could change again with the same time: its sum is used now, never kept.

export module sqmake.files;

import std;
import sqmake.sha256;

export namespace sqmake {

/// A file as it was when its sum was taken.
struct FileFact {
    std::int64_t time = 0;    // nanoseconds, the file system's clock
    std::uintmax_t size = 0;
    Digest sum{};
    bool sure = false;        // old enough that its time says it all
};

/// The first 64 bits of a sum: what sqmake's own records compare.
[[nodiscard]] inline std::uint64_t short_sum(const Digest& d) noexcept {
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < 8; ++i) v = v << 8 | std::to_integer<std::uint64_t>(d[i]);
    return v;
}

/// The sha256 of a file's contents; nullopt when it cannot be read.
[[nodiscard]] inline std::optional<Digest> sum_of_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    Sha256 h;
    std::array<char, 65536> buf{};
    while (in.read(buf.data(), buf.size()) || in.gcount() > 0) h.update(std::string_view(buf.data(), static_cast<std::size_t>(in.gcount())));
    return h.finish();
}

class Files {
public:
    /// The file now: nullopt when it is not there, or is no regular file.
    std::optional<FileFact> look(const std::string& path) {
        if (const auto it = now_.find(path); it != now_.end()) return it->second;
        return now_[path] = read(path);
    }
    /// Its contents' sum, in hex; nullopt when it cannot be read.
    std::optional<std::string> hex(const std::string& path) {
        const auto f = look(path);
        return f ? std::optional(to_hex(f->sum)) : std::nullopt;
    }
    /// The file may have changed in this build: look again.
    void forget(const std::string& path) { now_.erase(path); }

    /// What it was found to be, by whoever made it.
    void put(const std::string& path, std::optional<FileFact> f) { now_[path] = f; }

    /// What an earlier build knew.
    void remember(std::string path, FileFact f) {
        f.sure = true;
        known_.insert_or_assign(std::move(path), f);
    }
    /// Every fact worth keeping for the next build.
    [[nodiscard]] std::map<std::string, FileFact> facts() const {
        std::map<std::string, FileFact> out;
        for (const auto& [path, f] : known_) out.emplace(path, f);
        for (const auto& [path, f] : now_)
            if (f && f->sure) out.insert_or_assign(path, *f);
            else out.erase(path);
        return out;
    }

    static std::int64_t ticks(std::filesystem::file_time_type t) {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count();
    }

    /// The file read from the disk; `known`: what it was, its sum taken from
    /// there when its time and size are the same.
    static std::optional<FileFact> read(const std::string& path, const FileFact* known) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec)) return std::nullopt;
        FileFact f;
        f.time = ticks(std::filesystem::last_write_time(path, ec));
        if (ec) return std::nullopt;
        f.size = std::filesystem::file_size(path, ec);
        if (ec) return std::nullopt;
        if (known != nullptr && known->sure && known->time == f.time && known->size == f.size) return *known;
        constexpr std::int64_t tick = 20'000'000;  // longer than any kernel's clock tick
        f.sure = ticks(std::filesystem::file_time_type::clock::now()) - f.time > tick;
        const auto sum = sum_of_file(path);
        if (!sum) return std::nullopt;
        f.sum = *sum;
        return f;
    }

private:
    std::optional<FileFact> read(const std::string& path) const {
        const auto it = known_.find(path);
        return read(path, it == known_.end() ? nullptr : &it->second);
    }

    std::unordered_map<std::string, FileFact> known_;               // from the state file
    std::unordered_map<std::string, std::optional<FileFact>> now_;  // looked at in this build
};

}  // namespace sqmake
