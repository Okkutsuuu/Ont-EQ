// Ont-EQ: the per-process hub behind ont/shared.hpp. One low-priority thread analyses the output of
// every instance that somebody is watching.
// Part of a derivative of ZLEqualizer (AGPLv3).

#include "shared.hpp"

#include "core.hpp"

namespace ont::shared {
    struct Entry {
        juce::uint32 id{0};
        std::function<double()> sample_rate;
        juce::String name;            // guarded by the hub's list lock
        const Tap* tap{nullptr};      // only touched by the analysis thread, inside the hub's work lock
        std::atomic<int> watchers{0};

        // the analysis thread's own memory of this instance: never shared with another entry
        Spectrum fast;
        Grid slow_power{};
        double heard_s{0.0}, quiet_s{10.0}, last_ms{0.0};

        // what readers see. A sequence counter makes a read consistent without a lock: odd while
        // the analysis thread is writing, and a reader retries if it changed under it.
        std::atomic<juce::uint32> seq{0};
        std::array<std::atomic<float>, kPoints> fast_db{}, slow_db{};
        std::atomic<bool> live{false};
    };

    namespace {
        constexpr double kSlowSeconds = 2.5;
        constexpr int kPeriodMs = 25;

        class Hub final : private juce::Thread {
        public:
            Hub() : juce::Thread("Ont-EQ shared spectra") {}

            ~Hub() override { stopThread(2000); }

            juce::uint32 add(const Tap* tap, std::function<double()> sample_rate) {
                const juce::ScopedLock life(life_);
                auto e = std::make_shared<Entry>();
                e->tap = tap;
                e->sample_rate = std::move(sample_rate);
                const juce::ScopedLock sl(lock_);
                e->id = next_++;
                e->name = "Ont-EQ " + juce::String(static_cast<int>(e->id));
                entries_.push_back(std::move(e));
                return next_ - 1;
            }

            void remove(const juce::uint32 id) {
                const juce::ScopedLock life(life_);
                bool empty;
                {
                    // the analysis thread only touches a tap inside the work lock: once this returns,
                    // the tap can be destroyed
                    const juce::ScopedLock work(work_);
                    const juce::ScopedLock sl(lock_);
                    for (auto& e : entries_) {
                        if (e->id != id) continue;
                        e->tap = nullptr;
                        e->live.store(false, std::memory_order_relaxed);
                    }
                    std::erase_if(entries_, [id](const auto& e) { return e->id == id; });
                    empty = entries_.empty();
                }
                if (empty) stopThread(2000);
            }

            void setName(const juce::uint32 id, const juce::String& name) {
                const juce::ScopedLock sl(lock_);
                for (auto& e : entries_) if (e->id == id && name.isNotEmpty()) e->name = name;
            }

            std::vector<Info> others(const juce::uint32 self) {
                const juce::ScopedLock sl(lock_);
                std::vector<Info> out;
                for (const auto& e : entries_) if (e->id != self) out.push_back({e->id, e->name});
                return out;
            }

            std::unique_ptr<Watch> watch(const juce::uint32 id) {
                const juce::ScopedLock life(life_);
                std::shared_ptr<Entry> found;
                {
                    const juce::ScopedLock sl(lock_);
                    for (const auto& e : entries_) if (e->id == id) found = e;
                }
                if (found == nullptr) return nullptr;
                auto w = std::make_unique<Watch>(std::move(found));
                if (!isThreadRunning()) startThread(juce::Thread::Priority::low);
                notify();
                return w;
            }

        private:
            juce::CriticalSection lock_; // the entry list and the names: held for moments only
            juce::CriticalSection work_; // held by the analysis thread while it reads taps
            juce::CriticalSection life_; // adding, removing, starting and stopping
            std::vector<std::shared_ptr<Entry>> entries_;
            std::vector<std::shared_ptr<Entry>> watched_; // the analysis thread's working copy
            juce::uint32 next_{1};
            Analyzer analyzer_;
            Grid raw_{};

            void listen(Entry& e) {
                const auto sr = e.sample_rate();
                if (e.tap == nullptr || sr < 8000.0) return;
                const auto now = juce::Time::getMillisecondCounterHiRes();
                const auto dt = e.last_ms > 0.0 ? juce::jlimit(.001, .5, (now - e.last_ms) * .001) : kPeriodMs * .001;
                e.last_ms = now;
                analyzer_.analyse(*e.tap, true, sr, raw_);
                e.fast.follow(raw_, dt);
                if (audible(raw_)) {
                    // a plain mean while it warms up, then a 2.5 s average: where the track lives, not one hit
                    e.heard_s += dt;
                    e.quiet_s = 0.0;
                    const auto k = static_cast<float>(std::max(1.0 - std::exp(-dt / kSlowSeconds), dt / std::max(dt, e.heard_s)));
                    for (size_t i = 0; i < kPoints; ++i) e.slow_power[i] += k * (raw_[i] - e.slow_power[i]);
                } else {
                    e.quiet_s += dt;
                }
                e.seq.fetch_add(1, std::memory_order_acq_rel);
                for (size_t i = 0; i < kPoints; ++i) {
                    e.fast_db[i].store(e.fast.db[i], std::memory_order_relaxed);
                    e.slow_db[i].store(powerToDb(e.slow_power[i]), std::memory_order_relaxed);
                }
                e.live.store(e.heard_s > 0.0 && e.quiet_s < 1.5, std::memory_order_relaxed);
                e.seq.fetch_add(1, std::memory_order_release);
            }

            void run() override {
                while (!threadShouldExit()) {
                    const auto start = juce::Time::getMillisecondCounterHiRes();
                    {
                        const juce::ScopedLock work(work_);
                        watched_.clear();
                        {
                            const juce::ScopedLock sl(lock_);
                            for (const auto& e : entries_) if (e->watchers.load(std::memory_order_relaxed) > 0) watched_.push_back(e);
                        }
                        for (const auto& e : watched_) listen(*e);
                    }
                    if (watched_.empty()) wait(500); // nobody is looking: a new watcher wakes this up
                    else wait(std::max(1, kPeriodMs - static_cast<int>(juce::Time::getMillisecondCounterHiRes() - start)));
                }
                watched_.clear();
            }
        };

        Hub& hub() {
            static Hub h;
            return h;
        }
    }

    Watch::Watch(std::shared_ptr<Entry> entry) : entry_(std::move(entry)) { entry_->watchers.fetch_add(1, std::memory_order_relaxed); }

    Watch::~Watch() { entry_->watchers.fetch_sub(1, std::memory_order_relaxed); }

    juce::uint32 Watch::id() const { return entry_->id; }

    bool Watch::read(Grid& fast, Grid& slow) const {
        const auto& e = *entry_;
        for (int tries = 0; tries < 8; ++tries) {
            const auto before = e.seq.load(std::memory_order_acquire);
            if (before & 1u) continue;
            for (size_t i = 0; i < kPoints; ++i) {
                fast[i] = e.fast_db[i].load(std::memory_order_relaxed);
                slow[i] = e.slow_db[i].load(std::memory_order_relaxed);
            }
            if (e.seq.load(std::memory_order_acquire) == before) break;
        }
        return e.live.load(std::memory_order_relaxed);
    }

    juce::uint32 add(const Tap* tap, std::function<double()> sample_rate) { return hub().add(tap, std::move(sample_rate)); }

    void remove(const juce::uint32 id) { hub().remove(id); }

    void setName(const juce::uint32 id, const juce::String& name) { hub().setName(id, name); }

    std::vector<Info> others(const juce::uint32 self) { return hub().others(self); }

    std::unique_ptr<Watch> watch(const juce::uint32 id) { return hub().watch(id); }
}
