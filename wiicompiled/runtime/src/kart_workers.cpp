// mkw100: see kart_workers.h.

#include "kart_workers.h"
#include "local_vs.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <thread>
#include <utility>

#if defined(__x86_64__)
#include <immintrin.h>
#endif

namespace KartWorkers {
namespace {

using Clock = std::chrono::steady_clock;

constexpr int kSpinsBeforeYield = 4000;    // a neighbour is usually done within microseconds
constexpr auto kSpinBetweenLoops = std::chrono::microseconds(200);  // the second loop follows the first at once

void Pause() {
#if defined(__x86_64__)
    _mm_pause();
#elif defined(__aarch64__)
    __asm__ __volatile__("yield");
#endif
}

struct alignas(64) PerThread {
    double work = 0, wait = 0;
    uint64_t waits = 0, laterWaits = 0;
    Stats::Later later[48] = {};  // by caller; the last one takes all that do not fit
};

enum class State : uint8_t { Free, Claimed, Done };

struct Loop {
    const Plan* plan = nullptr;
    uint32_t count = 0, end = 0;  // end: karts handed out (count - 1 with lastOnCaller)
    bool schedule = false;
    Work work = nullptr;
    Around around = nullptr;
    void* user = nullptr;
    alignas(64) std::atomic<uint32_t> next{0};
    alignas(64) std::atomic<uint32_t> low{0};     // every kart below this one is done
    alignas(64) std::atomic<int> inside{0};       // helpers still in the loop
};

Loop g_loop;
std::unique_ptr<std::atomic<State>[]> g_state;
std::vector<uint32_t> g_claimEnd;                 // exclusive scan limit for each unfinished prefix
std::vector<uint32_t> g_fenceBelow;               // per kart: 1 + the nearest fence below it, 0 without one
uint32_t g_capacity = 0;
PerThread g_perThread[kMaxThreads];
Stats g_stats;

int g_threads = 1;                                // asked for
int g_started = 0;                                // helper threads that exist
// The loop's number << 8 | how many helpers take part in it. One word, so a helper that sat out a loop and wakes late cannot
// take the next loop's helper count for the old loop's number.
alignas(64) std::atomic<uint32_t> g_generation{0};

thread_local int t_thread = -1;
thread_local uint32_t t_kart = 0;
void (*g_ordered)() = nullptr;                    // RunAlone
thread_local KartWorkers::Turn* t_turn = nullptr;  // TakeTurn

template <typename Ready>
void WaitUntil(PerThread& me, Ready ready) {
    if (ready()) return;
    const auto from = Clock::now();
    for (int spins = 0; !ready(); ++spins) {
        if (spins < kSpinsBeforeYield) Pause();
        else std::this_thread::yield();
    }
    ++me.waits;
    me.wait += std::chrono::duration<double>(Clock::now() - from).count();
}

// seq_cst on purpose: of two threads finishing neighbours at least one has to see the other's kart, or `low` stays behind.
void Done(uint32_t kart) {
    g_state[kart].store(State::Done);
    uint32_t low = g_loop.low.load();
    if (low != kart) return;  // the worker publishing the prefix rechecks its new boundary
    while (low < g_loop.count && g_state[low].load() == State::Done) {
        // publish a whole completed run at once. the winner rechecks the boundary after publishing.
        uint32_t next = low + 1;
        while (next < g_loop.count && g_state[next].load() == State::Done) ++next;
        if (!g_loop.low.compare_exchange_strong(low, next)) return;
        low = next;
    }
}

// always start at the first unfinished kart. it has no outstanding dependencies, so even if
// every later kart calls waitforearlier, the thread finishing the prefix can keep advancing it.
bool ClaimReady(uint32_t& kart) {
    const Plan& plan = *g_loop.plan;
    const uint32_t low = g_loop.low.load(std::memory_order_acquire);
    if (low >= g_loop.end) {
        kart = g_loop.end;
        return true;
    }
    const uint32_t end = g_claimEnd[low];
    for (uint32_t i = low; i < end; ++i) {
        if (g_state[i].load(std::memory_order_relaxed) != State::Free) continue;
        uint32_t w = plan.first[i];
        for (; w < plan.first[i + 1]; ++w) {
            const uint32_t other = plan.waits[w];
            if (other >= low && g_state[other].load(std::memory_order_acquire) != State::Done) break;
        }
        if (w != plan.first[i + 1]) continue;
        State expected = State::Free;
        if (g_state[i].compare_exchange_strong(expected, State::Claimed, std::memory_order_relaxed)) {
            kart = i;
            return true;
        }
    }
    return false;
}

void WaitForDependencies(uint32_t kart, PerThread& me) {
    const Plan& plan = *g_loop.plan;
    if (const uint32_t fence = g_fenceBelow[kart]; fence != 0) {
        WaitUntil(me, [&] { return g_state[fence - 1].load(std::memory_order_acquire) == State::Done; });
    }
    if (g_fenceBelow[kart + 1] == kart + 1) {  // a fence itself
        WaitUntil(me, [&] { return g_loop.low.load(std::memory_order_acquire) >= kart; });
    }
    for (uint32_t w = plan.first[kart]; w < plan.first[kart + 1]; ++w) {
        const uint32_t other = plan.waits[w];
        WaitUntil(me, [&] { return g_state[other].load(std::memory_order_acquire) == State::Done; });
    }
}

void RunKart(uint32_t kart, int thread, PerThread& me) {
    if (g_loop.plan == nullptr) {  // RunFree
        t_kart = 0;  // waits for nobody
        g_loop.work(g_loop.user, thread, kart);
        return;
    }
    if (!g_loop.schedule) WaitForDependencies(kart, me);
    t_kart = kart;
    g_loop.work(g_loop.user, thread, kart);
    Done(kart);
}

void TakeKarts(int thread) {
    PerThread& me = g_perThread[thread];
    const auto from = Clock::now();
    const double waited = me.wait;
    t_thread = thread;
    bool begun = false;  // a helper that comes too late for a kart does not set anything up
    for (;;) {
        uint32_t kart;
        if (g_loop.schedule) WaitUntil(me, [&] { return ClaimReady(kart); });
        else kart = g_loop.next.fetch_add(1, std::memory_order_relaxed);
        if (kart >= g_loop.end) break;
        if (!begun && g_loop.around != nullptr) g_loop.around(g_loop.user, thread, true);
        begun = true;
        RunKart(kart, thread, me);
    }
    if (begun && g_loop.around != nullptr) g_loop.around(g_loop.user, thread, false);
    t_thread = -1;
    if (g_loop.plan != nullptr) me.work += std::chrono::duration<double>(Clock::now() - from).count() - (me.wait - waited);
}

void Helper(int thread) {
    uint32_t seen = 0;
    for (;;) {
        const auto from = Clock::now();
        for (int spins = 1; g_generation.load(std::memory_order_acquire) == seen; ++spins) {
            Pause();
            if (spins % 256 == 0 && Clock::now() - from > kSpinBetweenLoops) g_generation.wait(seen, std::memory_order_acquire);
        }
        // A loop does not end before all its helpers left it, so only loops without this helper can be missed here.
        seen = g_generation.load(std::memory_order_acquire);
        if (thread > int(seen & 0xFF)) continue;
        TakeKarts(thread);
        g_loop.inside.fetch_sub(1, std::memory_order_release);
    }
}

// Tells the helper threads about a loop; the caller joins in with TakeKarts(0).
void Start(int helpers, Work work, Around around, void* user) {
    g_loop.work = work;
    g_loop.around = around;
    g_loop.user = user;
    g_loop.next.store(0, std::memory_order_relaxed);
    g_loop.low.store(0, std::memory_order_relaxed);
    g_loop.inside.store(helpers, std::memory_order_relaxed);
    if (helpers > 0) {
        const uint32_t number = (g_generation.load(std::memory_order_relaxed) >> 8) + 1;
        g_generation.store(number << 8 | uint32_t(helpers), std::memory_order_release);
        g_generation.notify_all();
    }
}

}  // namespace

void SetThreads(int threads) { g_threads = std::clamp(threads, 1, kMaxThreads); }
int Threads() { return g_threads; }
int CurrentThread() { return t_thread; }
uint32_t CurrentKart() { return t_kart; }
void Relax() { Pause(); }

void TakeTurn(Turn& turn) {
    if (t_thread < 0 || t_turn == &turn || g_ordered != nullptr) return;
    EndTurn();
    WaitUntil(g_perThread[t_thread], [&] { return !turn.taken.load(std::memory_order_relaxed) && !turn.taken.exchange(true, std::memory_order_acquire); });
    t_turn = &turn;
}

void EndTurn() {
    if (Turn* turn = std::exchange(t_turn, nullptr)) turn->taken.store(false, std::memory_order_release);
}

void WaitForEarlier(const char* who) {
    if (t_thread < 0) return;
    if (g_ordered != nullptr) return g_ordered();
    PerThread& me = g_perThread[t_thread];
    const uint32_t kart = t_kart;
    if (g_loop.low.load(std::memory_order_acquire) >= kart) return;
    // The earlier karts may be waiting for this one's turn.
    const struct Away {
        Turn* had = t_turn;
        Away() { EndTurn(); }
        ~Away() { if (had != nullptr) TakeTurn(*had); }
    } away;
    ++me.laterWaits;
    const double before = me.wait;
    WaitUntil(me, [&] { return g_loop.low.load(std::memory_order_acquire) >= kart; });
    Stats::Later* l = me.later;
    while (l != std::end(me.later) - 1 && l->who != nullptr && l->who != who) ++l;
    if (l->who == nullptr) l->who = who;
    ++l->count;
    l->seconds += me.wait - before;
}

// RunAlone (tests) keeps no states: there the caller waits as before.
bool IsDone(uint32_t kart) { return g_ordered == nullptr && g_state[kart].load(std::memory_order_acquire) == State::Done; }

void Run(const Plan& plan, uint32_t count, Work work, Around around, void* user, bool lastOnCaller) {
    if (count == 0) return;
    const auto from = Clock::now();
    if (count > g_capacity) {
        g_capacity = count;
        g_state = std::make_unique<std::atomic<State>[]>(count);
        g_fenceBelow.resize(count + 1);
        g_claimEnd.resize(count);
    }
    for (uint32_t i = 0; i < count; ++i) g_state[i].store(State::Free, std::memory_order_relaxed);
    const int helpers = std::min<int>(g_threads - 1, int(count) - 1);
    for (; g_started < helpers; ++g_started) std::thread(Helper, g_started + 1).detach();

    static const bool schedule = [] {
        const char* v = std::getenv("MKW100_TEST_SCHEDULE");
        return v == nullptr || std::atoi(v) != 0;
    }();
    g_loop.schedule = schedule && count >= LocalVs::LargeFieldFrom() && helpers > 0;
    g_loop.plan = &plan;
    g_loop.count = count;
    g_loop.end = lastOnCaller ? count - 1 : count;
    if (g_loop.schedule) {
        // a fence runs by itself. every earlier scan stops just before it.
        constexpr uint32_t lookahead = 64;
        uint32_t begin = 0;
        for (const uint32_t fence : plan.fences) {
            if (fence >= g_loop.end) break;
            for (; begin < fence; ++begin) g_claimEnd[begin] = std::min(begin + lookahead, fence);
            g_claimEnd[fence] = fence + 1;
            begin = fence + 1;
        }
        for (; begin < g_loop.end; ++begin) g_claimEnd[begin] = std::min(begin + lookahead, g_loop.end);
    } else {
        for (uint32_t i = 0, f = 0, below = 0; i <= count; ++i) {
            g_fenceBelow[i] = below;  // fences below i
            if (f < plan.fences.size() && plan.fences[f] == i) {
                below = i + 1;
                ++f;
            }
        }
    }
    Start(helpers, work, around, user);
    TakeKarts(0);
    PerThread& me = g_perThread[0];
    if (lastOnCaller) {
        WaitUntil(me, [&] { return g_loop.low.load(std::memory_order_acquire) >= count - 1; });
        t_thread = 0;
        if (around != nullptr) around(user, 0, true);
        RunKart(count - 1, 0, me);
        if (around != nullptr) around(user, 0, false);
        t_thread = -1;
    }
    WaitUntil(me, [&] { return g_loop.inside.load(std::memory_order_acquire) == 0; });

    ++g_stats.loops;
    g_stats.karts += count;
    g_stats.wallSeconds += std::chrono::duration<double>(Clock::now() - from).count();
}

void RunFree(uint32_t count, Work work, Around around, void* user) {
    if (count == 0) return;
    const int helpers = std::min<int>(g_threads - 1, int(count) - 1);
    for (; g_started < helpers; ++g_started) std::thread(Helper, g_started + 1).detach();
    g_loop.schedule = false;
    g_loop.plan = nullptr;
    g_loop.count = g_loop.end = count;
    Start(helpers, work, around, user);
    TakeKarts(0);
    for (int spins = 0; g_loop.inside.load(std::memory_order_acquire) != 0; ++spins) {
        if (spins < kSpinsBeforeYield) Pause(); else std::this_thread::yield();
    }
}

void RunAlone(uint32_t count, Work work, Around around, void* user, void (*ordered)()) {
    if (count == 0) return;
    g_ordered = ordered;
    for (const int thread : {1, 0}) {
        t_thread = thread;
        around(user, thread, true);
        for (t_kart = thread == 1 ? 0 : count - 1; t_kart < (thread == 1 ? count - 1 : count); ++t_kart) work(user, thread, t_kart);
        around(user, thread, false);
    }
    t_thread = -1;
    g_ordered = nullptr;
}

Stats TakeStats() {
    Stats s = g_stats;
    g_stats = {};
    for (PerThread& t : g_perThread) {
        s.workSeconds += t.work;
        s.waitSeconds += t.wait;
        s.waits += t.waits;
        s.laterWaits += t.laterWaits;
        for (const Stats::Later& l : t.later) {
            if (l.who == nullptr) continue;
            const auto same = std::find_if(s.later.begin(), s.later.end(), [&](const Stats::Later& o) { return o.who == l.who; });
            if (same == s.later.end()) s.later.push_back(l);
            else { same->count += l.count; same->seconds += l.seconds; }
        }
        t = {};
    }
    std::sort(s.later.begin(), s.later.end(), [](const Stats::Later& a, const Stats::Later& b) { return a.seconds > b.seconds; });
    return s;
}

}  // namespace KartWorkers
