#include "host_context.h"

#include <cstdint>
#include <cstdlib>
#include <vector>

// Save states: 64-bit Windows and Apple silicon Macs can copy a context so far. The others say so.
#if (defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))) || (defined(__APPLE__) && defined(__aarch64__))
constexpr bool kCopies = true;
#else
constexpr bool kCopies = false;
#endif

namespace {
// The worker yields twice; each return to the scheduler must preserve both
// context identities and the worker's continuation point.
HostContext::Handle g_scheduler = nullptr;
HostContext::Handle g_worker = nullptr;
int g_steps = 0;
int g_seen = 0;

void Worker(void*)
{
    volatile int own = 5;  // on the stack that is copied
    if (!HostContext::IsCurrent(g_worker)) {
        std::abort();
    }
    ++g_steps;
    HostContext::Switch(g_scheduler);
    if (!HostContext::IsCurrent(g_worker)) {
        std::abort();
    }
    own = own + 1;
    g_seen = own;
    ++g_steps;
    HostContext::Switch(g_scheduler);
}

// The same for a state on disk: the copy goes on on the stack of another context, with an address of its own stack in use.
HostContext::Handle g_other = nullptr;
int g_moved = 0;

void Mover(void*)
{
    volatile int own = 7;
    volatile int* volatile where = &own;
    HostContext::Switch(g_scheduler);
    own = own + 1;
    // The address has moved with the stack, or this is not the variable that was just counted up.
    g_moved = *where == 8 && where == &own ? g_moved + 1 : -100;
    HostContext::Switch(g_scheduler);
}

// The game's main thread runs on the scheduler's own stack and is copied up to a variable, whose address need not be a whole word.
const void* g_top = nullptr;
bool g_wholeWords = false;

void Looker(void*)
{
    HostContext::Copied copied;
    g_wholeWords = HostContext::Copy(g_scheduler, g_top, copied) && copied.stack.size() % sizeof(void*) == 0 &&
                   HostContext::CanPutMoved(copied, g_scheduler, g_top);
    HostContext::Switch(g_scheduler);
}

bool CopiesUpToAnyAddress()
{
    volatile char here[16] = {};
    g_top = const_cast<const char*>(&here[1]);
    const HostContext::Handle looker = HostContext::Create(64 * 1024, Looker, nullptr);
    HostContext::Switch(looker);
    HostContext::Destroy(looker);
    return g_wholeWords;
}

// Two 32-bit values next to each other are not to be taken for an address.
bool LeavesPairsAlone()
{
    for (const HostContext::Place& place : HostContext::Places()) {
        for (const std::uintptr_t pair : {0x20000000full, 0x300000002ull, 0x30000007dull, 0x2802f7440ull}) {
            if (pair - place.from < place.size) {
                return false;
            }
        }
    }
    return true;
}

void Idle(void*)
{
    std::abort();
}

bool MovesToAnotherStack()
{
    g_worker = HostContext::Create(64 * 1024, Mover, nullptr);
    g_other = HostContext::Create(64 * 1024, Idle, nullptr);
    HostContext::Switch(g_worker);
    HostContext::Copied copied;
    bool good = HostContext::Copy(g_worker, nullptr, copied);
    std::vector<HostContext::Place> before = HostContext::Places(), now = before;
    before.push_back(HostContext::StackOf(g_worker));
    now.push_back(HostContext::StackOf(g_other));
    before.back().name = now.back().name = "stack 1";
    const auto moves = HostContext::MovesBetween(before, now);
    good = good && moves.size() == before.size() && HostContext::CanPutMoved(copied, g_other, nullptr);
    if (good) {
        HostContext::Switch(g_worker);
        HostContext::Destroy(g_worker);  // its stack is gone, as after a restart
        g_worker = nullptr;
        HostContext::PutMoved(copied, g_other, nullptr, moves);
        HostContext::Switch(g_other);
        good = g_moved == 2;
    }
    if (g_worker) {
        HostContext::Destroy(g_worker);
    }
    HostContext::Destroy(g_other);
    return good;
}
} // namespace

int main()
{
    if (!HostContext::InitializeScheduler(&g_scheduler) ||
        !HostContext::IsCurrent(g_scheduler)) {
        return 1;
    }
    g_worker = HostContext::Create(64 * 1024, Worker, nullptr);
    if (!g_worker) {
        return 1;
    }

    HostContext::Switch(g_worker);
    if (g_steps != 1 || !HostContext::IsCurrent(g_scheduler)) {
        return 1;
    }
    HostContext::Copied copied;
    if (HostContext::CanCopy() != kCopies || HostContext::Copy(g_worker, nullptr, copied) != kCopies) {
        return 2;
    }
    HostContext::Switch(g_worker);
    if (g_steps != 2 || g_seen != 6 || !HostContext::IsCurrent(g_scheduler)) {
        return 1;
    }
    if (kCopies) {  // back to its first yield, so it takes the second step once more
        HostContext::PutBack(copied);
        HostContext::Switch(g_worker);
        if (g_steps != 3 || g_seen != 6 || !HostContext::IsCurrent(g_scheduler)) {
            return 3;
        }
    }

    HostContext::Destroy(g_worker);
    if (kCopies && !MovesToAnotherStack()) {
        return 4;
    }
    if (kCopies && !CopiesUpToAnyAddress()) {
        return 5;
    }
    if (kCopies && !LeavesPairsAlone()) {
        return 6;
    }
    HostContext::ShutdownScheduler(g_scheduler);
}
