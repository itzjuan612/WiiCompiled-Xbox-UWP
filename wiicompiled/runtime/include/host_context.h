#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// HostContext is the deliberately small boundary between the guest scheduler
// and the host's cooperative-context facility. Windows uses native Fibers;
// Linux uses libco's host backend; Intel macOS uses its System V x86-64 backend. macOS AArch64 uses
// the local assembly backend because it must preserve Darwin's platform-reserved
// x18 register, which libco's AArch64 backend does not save. Its handles are
// only valid on the thread that initialized the scheduler.
namespace HostContext {

using Handle = void*;
using Entry = void (*)(void*);

bool InitializeScheduler(Handle* scheduler);
void ShutdownScheduler(Handle scheduler);

Handle Create(std::size_t stackSize, Entry entry, void* argument);
void Destroy(Handle context);
bool IsCurrent(Handle context);
void Switch(Handle target);

// Save states (hle/save_state.cpp): a context that is not running can be copied, its registers and the part of its stack that is in use,
// and put back later in the same run. Only while nothing on that stack owns memory of the host.
struct Copied {
    Handle context = nullptr;
    std::uintptr_t from = 0;            // the lowest address in use
    std::vector<unsigned char> stack;   // from there up
    std::vector<unsigned char> registers;
};
// Whether this system can. On Windows the first call tries it out on a context of its own; call it on the scheduler's.
bool CanCopy();
// `top`: the end of the part to copy, null for all of the stack. False: the context does not look as expected.
bool Copy(Handle context, const void* top, Copied& out);
void PutBack(const Copied& copied);

// States on disk (hle/save_state_disk.h): after a restart the program, the stacks and all else are at other addresses. A copied stack has
// return addresses, addresses of variables and of places on stacks; each is moved with the block of memory it points into.
struct Place {
    std::string name;            // the same block has the same name in every run
    std::uintptr_t from = 0;
    std::uint64_t size = 0;
    std::uint64_t stamp = 0;     // another one: not the same content, such as a system file after an update
};
struct Move {
    std::uintptr_t from = 0;
    std::uint64_t size = 0;
    std::uintptr_t by = 0;       // added, modulo 2^64
};
// The program, the system's own files that a stack may name, and the variables of the thread that asks. On a Mac also the number that
// guards the stack, as a block of one byte: it is no address, but another one in every run too.
std::vector<Place> Places();
// All of a context's stack that can be used by now.
Place StackOf(Handle context);
// From one run to another. A block that is not there any more, or not the same, is left out.
std::vector<Move> MovesBetween(const std::vector<Place>& before, const std::vector<Place>& now);
std::uintptr_t Moved(std::uintptr_t address, const std::vector<Move>& moves);
// Puts a copy from another run into `context`, which is not running: the end of the copied part comes to `top`, null for the end of the
// stack. CanPutMoved first: whether there is room, and the same place within a page, as code counts on aligned places.
bool CanPutMoved(const Copied& copied, Handle context, const void* top);
void PutMoved(const Copied& copied, Handle context, const void* top, const std::vector<Move>& moves);
// Tests: words of the copy that look like addresses of memory in use, but are in none of the places.
std::vector<std::uintptr_t> Strays(const Copied& copied, const std::vector<Place>& places);

} // namespace HostContext
