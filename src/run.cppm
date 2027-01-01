// SPDX-License-Identifier: MIT
//
// sqmake.run: checking and running a plan (docs/spec.md §2.2, §6.1).
//
// A target is out of date when an output is missing; its command's hash
// differs from the last clean build's; or an input, a header its last
// compile read (its dependency file) or what a module it imports was made
// from does not hold what it held then. A compile that makes no module
// itself and said what it used (sqmake.used) is left alone when nothing it
// used changed. An input no target makes and that does not exist stops the
// build before anything runs.
//
// Commands run without a shell (posix_spawnp), up to `jobs` at once, each
// with its output collected and printed whole when it ends, so two never
// mix. The first failure stops new commands; those running finish. The
// state is saved as targets finish, once a second at most, so an interrupted
// build loses a second's work.

module;

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

extern "C" char** environ;

export module sqmake.run;

import std;
import sqmake.cache;
import sqmake.files;
import sqmake.graph;
import sqmake.progress;
import sqmake.state;
import sqmake.used;

export namespace sqmake {

struct RunOptions {
    std::size_t jobs = 1;
    bool explain = false;  // print the plan and why, run nothing
    bool quiet = false;    // no progress lines
    bool one_line = false;  // progress on one line, written over (a terminal's)
    std::string extra_hash;  // the toolchain's fingerprint, in every hash
    std::FILE* out = stdout;  // progress and commands' output (stderr under `call`)
    std::string cache;        // the shared cache's folder (cache_dir()); empty: none
};

struct RunResult {
    std::size_t ran = 0, failed = 0, up_to_date = 0;
    std::size_t cached = 0;  // of ran: put back from the cache, not run
    std::size_t kept = 0;    // left alone: what changed is nothing they used
};

/// One command's exit status and everything it wrote.
struct Ran {
    int status = -1;
    std::string output;
    std::vector<std::pair<std::string, std::optional<FileFact>>> made;  // a compile's outputs, as it left them
};

/// Runs argv without a shell, its stdout and stderr together into `output`.
inline Ran run_command(const std::vector<std::string>& argv) {
    Ran r;
    int fds[2];
    if (::pipe(fds) != 0) {
        r.output = "sqmake: cannot make a pipe\n";
        return r;
    }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fds[1], 1);
    posix_spawn_file_actions_adddup2(&actions, fds[1], 2);
    posix_spawn_file_actions_addclose(&actions, fds[0]);
    posix_spawn_file_actions_addclose(&actions, fds[1]);
    std::vector<char*> args;
    for (const std::string& a : argv) args.push_back(const_cast<char*>(a.c_str()));
    args.push_back(nullptr);
    pid_t pid = 0;
    const int err = ::posix_spawnp(&pid, args[0], &actions, nullptr, args.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    ::close(fds[1]);
    if (err != 0) {
        ::close(fds[0]);
        r.output = std::format("sqmake: cannot run {}: {}\n", argv[0], std::strerror(err));
        return r;
    }
    std::array<char, 8192> buf{};
    for (;;) {
        const ssize_t n = ::read(fds[0], buf.data(), buf.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        r.output.append(buf.data(), static_cast<std::size_t>(n));
    }
    ::close(fds[0]);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    r.status = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
    return r;
}

/// Runs argv without a shell, attached: its stdin and stderr are sqmake's,
/// its stdout `out` (sqmake's stdout, or stderr under `call`). For actions,
/// which may ask, or never end (a log followed until interrupted).
inline int run_attached(const std::vector<std::string>& argv, int out) {
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (out != 1) posix_spawn_file_actions_adddup2(&actions, out, 1);
    std::vector<char*> args;
    for (const std::string& a : argv) args.push_back(const_cast<char*>(a.c_str()));
    args.push_back(nullptr);
    pid_t pid = 0;
    const int err = ::posix_spawnp(&pid, args[0], &actions, nullptr, args.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    if (err != 0) {
        std::println(stderr, "sqmake: cannot run {}: {}", argv[0], std::strerror(err));
        return 127;
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
}

class Runner {
public:
    Runner(const Graph& graph, State& state, Files& files, RunOptions options)
        : graph_(graph), state_(state), files_(files), o_(std::move(options)), cache_(o_.cache, files) {
        const auto here = names_of_here();
        for (std::size_t i = 0; i < graph_.targets().size(); ++i) {
            const Target& t = graph_.at(i);
            if (t.bmi.empty()) continue;
            by_source_[plain(t.source)] = i;
            for (const auto& folder : here) by_source_[plain((folder / t.source).string())] = i;
            source_names_.insert(std::filesystem::path(t.source).filename().string());
            by_module_[t.module] = i;
        }
    }

    /// Builds the planned targets, in order where they depend on each other.
    std::expected<RunResult, std::string> run(const std::vector<std::size_t>& plan) {
        RunResult result;
        // Inputs no target makes must exist before anything runs.
        for (std::size_t i : plan) {
            for (const std::string& in : graph_.at(i).inputs) {
                if (!graph_.maker(in) && !std::filesystem::exists(in))
                    return std::unexpected(std::format("{} needs {}, which does not exist and no target makes", graph_.at(i).outputs[0], in));
            }
        }
        std::set<std::size_t> ran;  // targets that ran this build (with explain: that would)
        std::set<std::size_t> planned(plan.begin(), plan.end());
        // Waiting on: the targets each one's inputs come from.
        std::map<std::size_t, std::set<std::size_t>> waits;
        for (std::size_t i : plan)
            for (const std::string& in : graph_.at(i).inputs)
                if (auto m = graph_.maker(in); m && planned.contains(*m)) waits[i].insert(*m);

        std::deque<std::size_t> pending(plan.begin(), plan.end());
        std::size_t running = 0;
        bool stopped = false;
        std::mutex mu;
        std::condition_variable cv;
        std::vector<std::pair<std::size_t, Ran>> finished;
        std::vector<std::jthread> threads;
        const std::size_t total = std::ranges::count_if(plan, [&](std::size_t i) { return !graph_.at(i).alias(); });
        std::size_t counter = 0;
        std::size_t settled = 0;  // of total: nothing to run for them
        Progress progress(o_.out, o_.one_line && !o_.explain, o_.quiet);
        // One line counts what this build has to run: the rest are taken off
        // as they are found to be as they should.
        const auto show = [&] { progress.at(result.ran, total - settled); };
        const auto text_of = [](const Target& t) { return t.description.empty() ? t.outputs[0] : t.description; };

        auto ready = [&](std::size_t i) {
            for (std::size_t w : waits[i])
                if (!done_.contains(w)) return false;
            return true;
        };
        // A target made, by its command or from the cache: what it was made
        // from written down.
        auto record = [&](std::size_t i, std::uint64_t hash, const Started& started) {
            const Target& t = graph_.at(i);
            std::vector<std::string> deps;
            if (!t.depfile.empty())
                if (auto d = read_depfile(t.depfile)) deps = std::move(*d);
            state_.set(t.outputs[0], Record{hash, read_by(i, deps, started), imported_by(i).value_or(std::vector<VersionId>{}), false});
            if (!t.bmi.empty()) state_.keep_text(t.source);
            used_.erase(i);
            done_.insert(i);
            ran.insert(i);
            ++result.ran;
            save_soon();
            return deps;
        };
        auto settle = [&](std::size_t i, Ran& r) {
            const Target& t = graph_.at(i);
            progress.say(r.output);
            if (r.status != 0) {
                ++result.failed;
                stopped = true;
                // On one line: a compile's command is a screen of its own.
                progress.say(std::format("sqmake: {} failed (status {}){}\n", t.outputs[0], r.status,
                                         progress.one_line() ? " (--verbose says its command)" : ": " + quoted(t.command.argv)));
                return;
            }
            for (const std::string& o : t.outputs) files_.forget(o);
            for (auto& [path, fact] : r.made) files_.put(path, fact);
            const std::uint64_t hash = command_hash(t, o_.extra_hash);
            const auto deps = record(i, hash, started_[i]);
            started_.erase(i);
            if (!t.depfile.empty()) cache_.store(t, hash, deps);
        };

        while (!pending.empty() || running > 0) {
            // Launch what is ready.
            for (auto it = pending.begin(); !stopped && it != pending.end() && running < std::max<std::size_t>(o_.jobs, 1);) {
                const std::size_t i = *it;
                if (!ready(i)) {
                    ++it;
                    continue;
                }
                // An action waits until nothing runs and only actions are left:
                // it has the terminal to itself.
                if (graph_.at(i).action && !o_.explain &&
                    (running > 0 || std::ranges::any_of(pending, [&](std::size_t p) { return !graph_.at(p).action; }))) {
                    ++it;
                    continue;
                }
                it = pending.erase(it);
                const Target& t = graph_.at(i);
                const Verdict v = judge(i, ran);
                if (v.why.empty()) {
                    if (!v.kept.empty()) {
                        ++result.kept;
                        if (o_.explain) std::println(o_.out, "kept: {}\n    {}", text_of(t), v.kept);
                    }
                    ++result.up_to_date;
                    if (!t.alias()) ++settled;
                    done_.insert(i);
                    continue;
                }
                if (t.alias()) {  // an alias: its inputs are its work
                    done_.insert(i);
                    ran.insert(i);
                    continue;
                }
                if (t.action && !o_.explain) {
                    ++counter;
                    progress.clear();
                    if (!o_.quiet) {
                        if (progress.one_line()) std::println(o_.out, "sqmake: {}", text_of(t));
                        else std::println(o_.out, "[{}/{}] {}", counter, total, text_of(t));
                    }
                    std::fflush(o_.out);
                    int status = t.call ? t.call() : run_attached(t.command.argv, ::fileno(o_.out));
                    for (const auto& next : t.command.then) {
                        if (status != 0) break;
                        status = run_attached(next, ::fileno(o_.out));
                    }
                    if (status != 0) {
                        ++result.failed;
                        stopped = true;
                        std::println(o_.out, "sqmake: {} failed (status {}){}", t.outputs[0], status,
                                     t.call ? "" : ": " + quoted(t.command.argv));
                        break;
                    }
                    ++result.ran;
                    done_.insert(i);
                    ran.insert(i);
                    it = pending.begin();
                    continue;
                }
                ++counter;
                if (o_.explain) {
                    ++result.ran;  // with explain: what would run
                    std::println(o_.out, "[{}/{}] {}\n    because {}\n    {}", counter, total, text_of(t), v.why,
                                 t.call ? std::string("(the build file's Lua)") : quoted(t.command.argv));
                    for (const auto& next : t.command.then) std::println(o_.out, "    {}", quoted(next));
                    done_.insert(i);
                    ran.insert(i);
                    continue;
                }
                // Made before, on this device, by the same command from the
                // same inputs: put back from the cache.
                if (const std::uint64_t hash = command_hash(t, o_.extra_hash); cache_.restore(t, hash)) {
                    progress.start(counter, total, text_of(t), " (cached)");
                    for (const std::string& o : t.outputs) files_.forget(o);
                    record(i, hash, start_of(i));
                    ++result.cached;
                    show();
                    continue;
                }
                progress.start(counter, total, text_of(t));
                show();
                state_.forget(t.outputs[0]);
                started_[i] = start_of(i);
                std::error_code ec;
                for (const std::string& out : t.outputs)
                    if (auto parent = std::filesystem::path(out).parent_path(); !parent.empty()) std::filesystem::create_directories(parent, ec);
                ++running;
                threads.emplace_back([&, i] {
                    Ran r = make(graph_.at(i));
                    std::lock_guard lock(mu);
                    finished.emplace_back(i, std::move(r));
                    cv.notify_one();
                });
            }
            if (running == 0) break;  // all done, or a failure upstream leaves nothing ready
            std::unique_lock lock(mu);
            cv.wait(lock, [&] { return !finished.empty(); });
            auto batch = std::move(finished);
            finished.clear();
            lock.unlock();
            for (auto& [i, r] : batch) {
                --running;
                settle(i, r);
            }
            show();
        }
        if (!o_.explain) {
            state_.save(files_);
            if (!stopped) state_.tidy();
        }
        return result;
    }

    /// Each planned compile left alone over a change is compiled again beside
    /// its object and compared with it: what is not the same is put right and
    /// said, and the build says it failed. The same: it is as good as new.
    std::size_t check_kept(const std::vector<std::size_t>& plan, std::size_t& checked) {
        std::vector<std::size_t> kept;
        for (const std::size_t i : plan)
            if (const Record* r = state_.find(graph_.at(i).outputs[0]); r != nullptr && r->kept && !graph_.at(i).used.empty()) kept.push_back(i);
        checked = kept.size();
        std::vector<Ran> made(kept.size());
        std::atomic<std::size_t> next = 0;
        {
            std::vector<std::jthread> threads;
            for (std::size_t k = 0; k < std::min(kept.size(), std::max<std::size_t>(o_.jobs, 1)); ++k)
                threads.emplace_back([&] {
                    for (std::size_t at = next++; at < kept.size(); at = next++) {
                        const Target& t = graph_.at(kept[at]);
                        std::vector<std::string> argv = t.command.argv;
                        for (std::string& a : argv)
                            if (a == t.outputs[0] || a == t.depfile) a += ".check";
                        made[at] = run_command(argv);
                    }
                });
        }
        std::size_t wrong = 0;
        std::error_code ec;
        for (std::size_t k = 0; k < kept.size(); ++k) {
            const Target& t = graph_.at(kept[k]);
            const std::string fresh = t.outputs[0] + ".check";
            const Record* was = state_.find(t.outputs[0]);
            const auto now = Files::read(fresh, nullptr), had = Files::read(t.outputs[0], nullptr);
            std::filesystem::remove(t.depfile + ".check", ec);
            if (made[k].status == 0 && now && had && now->sum == had->sum) {
                Record r = *was;
                r.kept = false;
                state_.set(t.outputs[0], std::move(r));
                std::filesystem::remove(fresh, ec);
                continue;
            }
            ++wrong;
            std::print(o_.out, "{}", made[k].output);
            std::println(o_.out, "sqmake: {} was left alone, and should not have been", t.description);
            std::filesystem::remove(fresh, ec);
            state_.forget(t.outputs[0]);  // the next build makes it
        }
        state_.save(files_);
        return wrong;
    }

private:
    /// Whether to run a target: why, or how it came to be left alone.
    struct Verdict {
        std::string why;   // empty: it is as it should be
        std::string kept;  // and then: what changed, in nothing it used
    };
    /// What a target's inputs held when its command started.
    using Started = std::map<std::string, std::optional<std::uint64_t>>;

    static std::string plain(const std::string& path) { return std::filesystem::path(path).lexically_normal().string(); }

    /// Its command run, and, in the same thread, what follows from it: its
    /// outputs' sums, and what it used.
    Ran make(const Target& t) const {
        std::vector<std::string> argv = t.command.argv;
        const std::string hints = t.used.empty() ? std::string() : t.used + ".json";
        if (!hints.empty()) argv.insert(argv.end(), {"-Xclang", "-dump-minimization-hints=" + hints});
        Ran r = run_command(argv);
        for (const auto& next : t.command.then) {
            if (r.status != 0) break;
            Ran more = run_command(next);
            r.status = more.status;
            r.output += more.output;
        }
        if (!t.used.empty()) {
            std::error_code ec;
            std::filesystem::remove(t.used, ec);
            if (r.status == 0)
                if (const auto used = ours(read_hints(hints))) write_used(t.used, *used);
            std::filesystem::remove(hints, ec);
        }
        if (r.status == 0 && !t.depfile.empty())
            for (const std::string& o : t.outputs) r.made.emplace_back(o, Files::read(o, nullptr));
        return r;
    }

    /// The modules' sources among what a compile used, by the names the
    /// build gives them; nullopt when that cannot be relied on.
    std::optional<Used> ours(std::optional<Used> all) const {
        if (!all) return std::nullopt;
        Used used;
        for (auto& [file, ranges] : *all) {
            if (const auto it = by_source_.find(file); it != by_source_.end()) used[graph_.at(it->second).source] = std::move(ranges);
            // A module's source by a path that is not the build's: whose?
            else if (source_names_.contains(std::filesystem::path(file).filename().string()) && file.ends_with(".cppm")) return std::nullopt;
        }
        return used;
    }

    /// What a file holds as a target goes by it: its contents' sum, or for
    /// what a step makes that may do more than its outputs say, and for a
    /// folder, when it was made.
    std::optional<std::uint64_t> value(const std::string& path, bool by_time) {
        if (!by_time)
            if (const auto f = files_.look(path)) return short_sum(f->sum);
        std::error_code ec;
        const auto when = std::filesystem::last_write_time(path, ec);
        if (ec) return std::nullopt;
        return static_cast<std::uint64_t>(Files::ticks(when));
    }
    bool by_time(const std::string& path) const {
        const auto m = graph_.maker(path);
        if (m) return !graph_.at(*m).exact;
        std::error_code ec;
        return !std::filesystem::is_regular_file(path, ec);
    }
    static constexpr std::string_view time_of = "time of ";  // a version's file, when it is its time that counts

    Started start_of(std::size_t i) {
        Started s;
        for (const std::string& in : graph_.at(i).inputs)
            if (!is_bmi_of(i, in)) s[in] = value(in, by_time(in));
        return s;
    }
    /// A module a compile imports: its sources count (imported_by), not its file.
    bool is_bmi_of(std::size_t i, const std::string& in) const {
        if (graph_.at(i).source.empty()) return false;
        const auto m = graph_.maker(in);
        return m && graph_.at(*m).bmi == in;
    }

    /// The states of what a target that just ran was made from: its inputs as
    /// they were when it started, and the headers its dependency file names.
    std::vector<VersionId> read_by(std::size_t i, const std::vector<std::string>& deps, const Started& started) {
        const Target& t = graph_.at(i);
        std::vector<VersionId> out;
        const std::set<std::string> read(deps.begin(), deps.end());
        std::error_code ec;
        auto oldest = std::filesystem::file_time_type::max();
        for (const std::string& o : t.outputs) oldest = std::min(oldest, std::filesystem::last_write_time(o, ec));
        for (const auto& [in, held] : started)
            out.push_back(state_.version((by_time(in) ? std::string(time_of) : std::string()) + in, held.value_or(0)));
        for (const std::string& d : read) {
            if (is_bmi_of(i, d) || (started.contains(d) && !by_time(d))) continue;
            // Written since its compile: what was compiled is not known.
            const auto f = files_.look(d);
            const bool later = !f || f->time > Files::ticks(oldest);
            out.push_back(state_.version(d, later ? 0 : short_sum(f->sum)));
        }
        std::ranges::sort(out);
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }

    /// What a module is made from, and its own modules, sorted: the states
    /// of its source and headers, and its command's. nullopt: not known.
    const std::optional<std::vector<VersionId>>& made_from(std::size_t m) {
        if (const auto it = made_from_.find(m); it != made_from_.end()) return it->second;
        const Target& t = graph_.at(m);
        const Record* r = state_.find(t.outputs[0]);
        auto all = imported_by(m);
        if (r == nullptr) all.reset();
        if (all) {
            for (const VersionId v : r->read) {
                // With explain it was not compiled: the files as they are.
                const Version was = state_.at(v);
                const auto now = o_.explain && !was.file.starts_with(time_of) ? value(was.file, false) : was.sum;
                all->push_back(state_.version(was.file, now.value_or(0)));
            }
            all->push_back(state_.version(t.bmi, command_hash(t, o_.extra_hash)));
            std::ranges::sort(*all);
            all->erase(std::unique(all->begin(), all->end()), all->end());
        }
        return made_from_[m] = std::move(all);
    }
    /// The same of every module a target imports.
    std::optional<std::vector<VersionId>> imported_by(std::size_t i) {
        std::vector<VersionId> all;
        for (const std::string& in : graph_.at(i).inputs) {
            if (!is_bmi_of(i, in)) continue;
            const auto& one = made_from(*graph_.maker(in));
            if (!one) return std::nullopt;
            std::vector<VersionId> both;
            both.reserve(all.size() + one->size());
            std::ranges::set_union(all, *one, std::back_inserter(both));
            all = std::move(both);
        }
        return all;
    }

    /// Whether target i must run, and why. One left alone over a change is
    /// written down as made from what there is now.
    Verdict judge(std::size_t i, const std::set<std::size_t>& ran) {
        const Target& t = graph_.at(i);
        if (t.action) return {"it is an action: it runs whenever asked for", {}};
        if (t.alias()) {
            for (const std::string& in : t.inputs)
                if (auto m = graph_.maker(in); m && ran.contains(*m)) return {"an input was built", {}};
            return {};
        }
        std::error_code ec;
        for (const std::string& out : t.outputs)
            if (!std::filesystem::exists(out, ec)) return {std::format("{} does not exist", out), {}};
        const Record* rec = state_.find(t.outputs[0]);
        if (!rec) return {"it has not been built cleanly before", {}};
        if (rec->hash != command_hash(t, o_.extra_hash)) return {"its command changed", {}};
        std::set<std::string_view> read;
        for (const VersionId v : rec->read) {
            const Version& was = state_.at(v);
            const bool time = was.file.starts_with(time_of);
            const std::string file = time ? was.file.substr(time_of.size()) : was.file;
            read.insert(std::string_view(was.file).substr(time ? time_of.size() : 0));
            const auto m = graph_.maker(file);
            if (o_.explain && m && ran.contains(*m)) return {std::format("{} is built", file), {}};
            const auto now = value(file, time);
            if (!now) return {std::format("{}, which it read, is gone", file), {}};
            if (*now != was.sum) return {std::format("{} {}", file, time ? "was built" : "changed"), {}};
        }
        for (const std::string& in : t.inputs)
            if (!is_bmi_of(i, in) && !read.contains(in)) return {std::format("{} is new to it", in), {}};
        if (t.source.empty()) return {};
        const auto imported = imported_by(i);
        if (!imported) return {"a module it imports has not been built", {}};
        if (*imported == rec->imported) return {};
        Verdict v = over(i, *rec, *imported);
        if (v.why.empty() && !o_.explain) {
            Record now = *rec;
            now.imported = *imported;
            now.kept = true;
            state_.set(t.outputs[0], std::move(now));
        }
        return v;
    }

    // --- What its modules are made from changed: does it matter to it? ---

    struct Differs {
        std::optional<std::uint64_t> was, is;
    };
    Verdict over(std::size_t i, const Record& rec, const std::vector<VersionId>& now) {
        const Target& t = graph_.at(i);
        std::vector<VersionId> gone, come;
        std::vector<VersionId> before = rec.imported;
        std::ranges::sort(before);
        std::ranges::set_difference(before, now, std::back_inserter(gone));
        std::ranges::set_difference(now, before, std::back_inserter(come));
        std::map<std::string, Differs> differs;
        for (const VersionId v : gone) differs[state_.at(v).file].was = state_.at(v).sum;
        for (const VersionId v : come) differs[state_.at(v).file].is = state_.at(v).sum;
        if (differs.empty()) return {};
        if (t.used.empty()) return {differs.begin()->first + ", which a module it imports is made from, changed", {}};
        const Used* used = used_by(i);
        if (used == nullptr) return {"what it used of the modules it imports is not known", {}};

        // The modules it did not reach before: what they bring is said by the
        // import that brings them.
        std::set<std::string_view> fresh;
        bool lost = false;
        for (const auto& [file, d] : differs) {
            const auto m = graph_.maker(file);
            if (!m || graph_.at(*m).bmi != file) continue;
            if (d.was && d.is) return {std::format("how module {} is compiled changed", graph_.at(*m).module), {}};
            if (d.was) lost = true;
            else if (const Record* r = state_.find(graph_.at(*m).outputs[0]))
                for (const VersionId v : r->read) fresh.insert(state_.at(v).file);
        }
        std::vector<std::pair<std::string, const Change*>> changes;
        for (const auto& [file, d] : differs) {
            if (const auto m = graph_.maker(file); m && graph_.at(*m).bmi == file) continue;
            if (!d.was && fresh.contains(file)) continue;
            const auto source = by_source_.find(plain(file));
            const auto its = used->find(file);
            if (source == by_source_.end() || graph_.at(source->second).source != file) {
                if (d.was && !d.is && lost && its == used->end()) continue;  // a lost module's header
                return {std::format("{}, which a module it imports reads, changed", file), {}};
            }
            if (!d.is) {
                if (its != used->end()) return {std::format("it used {}, which it does not import any more", file), {}};
                continue;
            }
            if (!d.was) continue;
            const Change* c = change(file, *d.was, *d.is, before, now);
            if (c == nullptr) return {std::format("{} changed, and how is not known", file), {}};
            if (c->everything) return {std::format("{}: {}", file, c->reason), {}};
            if (its != used->end()) {
                if (c->whole_file) return {std::format("what {} includes changed, and it used it", file), {}};
                for (const LineRange& r : its->second)
                    for (const LineRange& l : c->lines)
                        if (r.from <= l.to && l.from <= r.to) return {std::format("{}:{} changed, and it used it", file, std::max(r.from, l.from)), {}};
            }
            changes.emplace_back(file, c);
        }
        // The names now declared, in its own text or in what it used.
        for (const auto& [file, c] : changes) {
            if (c->names.empty()) continue;
            for (const VersionId v : rec.read) {
                const Version& own = state_.at(v);
                if (own.file.starts_with(time_of)) continue;
                const auto* said = saying(*c, own.file, own.sum);
                if (said == nullptr) return {std::format("{} cannot be read", own.file), {}};
                if (!said->empty()) return {std::format("{} declares what {}:{} says", file, own.file, said->front()), {}};
            }
            for (const VersionId v : before) {
                const Version& theirs = state_.at(v);
                const auto its = used->find(theirs.file);
                if (its == used->end()) continue;
                const auto* said = saying(*c, theirs.file, theirs.sum);
                if (said == nullptr) return {std::format("{} changed, and how is not known", theirs.file), {}};
                for (const LineRange& r : its->second)
                    if (const auto at = std::ranges::lower_bound(*said, r.from); at != said->end() && *at <= r.to)
                        return {std::format("{} declares what {}:{} says, which it used", file, theirs.file, *at), {}};
            }
        }
        std::string what;
        for (const auto& [file, c] : changes) what = what.empty() ? file : what;
        if (changes.empty()) return {{}, "a module it imports now has others behind it, and it uses none of them"};
        if (changes.size() > 1) what += std::format(" and {} more", changes.size() - 1);
        return {{}, what + " changed, in nothing it uses"};
    }

    const Used* used_by(std::size_t i) {
        auto it = used_.find(i);
        if (it == used_.end()) it = used_.emplace(i, read_used(graph_.at(i).used)).first;
        return it->second ? &*it->second : nullptr;
    }

    /// A file's text in one of its states: as kept, or as it is.
    const std::string* text(const std::string& file, std::uint64_t sum) {
        auto it = texts_.find(sum);
        if (it == texts_.end()) {
            auto said = state_.text(sum);
            if (!said)
                if (const auto f = files_.look(file); f && short_sum(f->sum) == sum) {
                    std::ifstream in(file, std::ios::binary);
                    if (in) said.emplace((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                }
            it = texts_.emplace(sum, std::move(said)).first;
        }
        return it->second ? &*it->second : nullptr;
    }

    /// What changed between two states of a module's source, worked out once.
    const Change* change(const std::string& file, std::uint64_t was, std::uint64_t is, const std::vector<VersionId>& before,
                         const std::vector<VersionId>& now) {
        const auto key = std::pair(was, is);
        if (const auto it = changes_.find(key); it != changes_.end()) return &it->second;
        const std::string *a = text(file, was), *b = text(file, is);
        if (a == nullptr || b == nullptr) return nullptr;
        const auto in = [&](const std::vector<VersionId>& state) {
            return [&](const std::string& module) -> const std::string* {
                const auto m = by_module_.find(module);
                if (m == by_module_.end()) return nullptr;
                const std::string& source = graph_.at(m->second).source;
                for (const VersionId v : state)
                    if (state_.at(v).file == source) return text(source, state_.at(v).sum);
                return nullptr;
            };
        };
        return &changes_.emplace(key, change_between(*a, *b, in(before), in(now))).first->second;
    }

    /// The lines of a file that say a name a change declares.
    const std::vector<std::uint32_t>* saying(const Change& c, const std::string& file, std::uint64_t sum) {
        const auto key = std::pair(&c, sum);
        if (const auto it = saying_.find(key); it != saying_.end()) return &it->second;
        auto clean = clean_.find(sum);
        if (clean == clean_.end()) {
            const std::string* t = text(file, sum);
            if (t == nullptr) return nullptr;
            clean = clean_.emplace(sum, useddetail::without_comments(*t)).first;
        }
        return &saying_.emplace(key, lines_saying(clean->second, c.names)).first->second;
    }

    void save_soon() {
        const auto now = std::chrono::steady_clock::now();
        if (now - saved_ < std::chrono::seconds(1)) return;
        state_.save(files_);
        saved_ = std::chrono::steady_clock::now();
    }

    const Graph& graph_;
    State& state_;
    Files& files_;
    RunOptions o_;
    Cache cache_;
    std::set<std::size_t> done_;
    std::chrono::steady_clock::time_point saved_ = std::chrono::steady_clock::now();

    std::unordered_map<std::string, std::size_t> by_source_, by_module_;  // the modules' targets; a source by each of its names
    std::unordered_set<std::string> source_names_;                        // their sources' file names
    std::map<std::size_t, Started> started_;
    std::map<std::size_t, std::optional<std::vector<VersionId>>> made_from_;
    std::map<std::size_t, std::optional<Used>> used_;
    std::unordered_map<std::uint64_t, std::optional<std::string>> texts_;
    std::unordered_map<std::uint64_t, std::string> clean_;
    std::map<std::pair<std::uint64_t, std::uint64_t>, Change> changes_;
    std::map<std::pair<const Change*, std::uint64_t>, std::vector<std::uint32_t>> saying_;
};

}  // namespace sqmake
