#include "host_context.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <iterator>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// The App (Store/UWP) partition gates the CreateFiber/ConvertThreadToFiber
// *declarations* behind WINAPI_PARTITION_DESKTOP in winbase.h, but the symbols
// are importable (proven by Launcher/uwp-smoke/fiber_import_probe.bat, which
// links). The other fiber APIs (SwitchToFiber/DeleteFiber/ConvertFiberToThread)
// are already App-partition and GetCurrentFiber is a TEB inline (winnt.h), so
// only these two need a local prototype on UWP. Native desktop (and the
// SYSTEM/GAMES partitions) get them from the SDK, so this is a no-op there.
#if !WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP | WINAPI_PARTITION_SYSTEM | WINAPI_PARTITION_GAMES)
extern "C" {
LPVOID WINAPI CreateFiber(SIZE_T dwStackSize, LPFIBER_START_ROUTINE lpStartAddress, LPVOID lpParameter);
LPVOID WINAPI ConvertThreadToFiber(LPVOID lpParameter);
}
#endif
#elif defined(__APPLE__) && defined(__aarch64__)
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

// What the compiler puts at the end of a function's variables and compares before it returns. Another number in every run.
extern "C" std::uintptr_t __stack_chk_guard;

extern "C" void mkw_co_switch(void** targetSp, void** sourceSp);
extern "C" void* mkw_co_init(void* stackTop, void (*entry)(void*), void* argument);
#elif defined(__linux__) || (defined(__APPLE__) && defined(__x86_64__))
#include <libco.h>

#include <cstdlib>
#include <unordered_map>
#else
#error "HostContext needs a supported cooperative-context backend"
#endif

namespace HostContext {

#if defined(_WIN32)

namespace {
thread_local bool g_convertedScheduler = false;
}

bool InitializeScheduler(Handle* scheduler)
{
    void* context = ConvertThreadToFiber(nullptr);
    g_convertedScheduler = context != nullptr;
    if (!context) {
        context = GetCurrentFiber();
    }
    *scheduler = context;
    return context != nullptr;
}

void ShutdownScheduler(Handle scheduler)
{
    if (scheduler && g_convertedScheduler) {
        ConvertFiberToThread();
    }
    g_convertedScheduler = false;
}

Handle Create(std::size_t stackSize, Entry entry, void* argument)
{
    return CreateFiber(stackSize, entry, argument);
}

void Destroy(Handle context)
{
    if (context) {
        DeleteFiber(context);
    }
}

bool IsCurrent(Handle context)
{
    return context != nullptr && GetCurrentFiber() == context;
}

void Switch(Handle target)
{
    SwitchToFiber(target);
}

#if defined(__x86_64__) || defined(_M_X64)

namespace {
// Where SwitchToFiber keeps what it needs of a fiber that is not running. Not documented, the same in every 64-bit Windows so far; CanCopy
// tries it out before anything relies on it.
constexpr std::size_t kFiberStackBase = 0x10, kFiberStackLimit = 0x18, kFiberRegisters = 0x30;

std::uintptr_t FiberWord(Handle context, std::size_t offset)
{
    std::uintptr_t value = 0;
    std::memcpy(&value, static_cast<unsigned char*>(context) + offset, sizeof value);
    return value;
}

// The end of the part that is copied, in whole words.
std::uintptr_t TopFor(Handle context, const void* top)
{
    return top ? (reinterpret_cast<std::uintptr_t>(top) + sizeof(void*) - 1) & ~(sizeof(void*) - 1) : FiberWord(context, kFiberStackBase);
}

struct Trial {
    Handle back = nullptr;
    int steps = 0;
};

void CALLBACK RunTrial(void* argument)
{
    Trial& trial = *static_cast<Trial*>(argument);
    volatile int steps = 0;  // on the stack that is copied
    for (;;) {
        steps = steps + 1;
        trial.steps = steps;
        SwitchToFiber(trial.back);
    }
}

// Three steps, then back to after the first: the next one has to be the second again.
bool TryCopying()
{
    // With a shadow stack there is a second one that cannot be put back. The headers have this function from Windows 8 on only.
    using GetPolicy = BOOL(WINAPI*)(HANDLE, PROCESS_MITIGATION_POLICY, PVOID, SIZE_T);
    const auto getPolicy = reinterpret_cast<GetPolicy>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetProcessMitigationPolicy")));
    PROCESS_MITIGATION_USER_SHADOW_STACK_POLICY shadow{};
    if (getPolicy && getPolicy(GetCurrentProcess(), ProcessUserShadowStackPolicy, &shadow, sizeof shadow) && shadow.EnableUserShadowStack) {
        return false;
    }
    Trial trial;
    trial.back = GetCurrentFiber();
    const Handle fiber = CreateFiber(64 * 1024, RunTrial, &trial);
    if (!fiber) {
        return false;
    }
    Copied copied;
    SwitchToFiber(fiber);
    bool works = trial.steps == 1 && Copy(fiber, nullptr, copied);
    if (works) {
        SwitchToFiber(fiber);
        SwitchToFiber(fiber);
        works = trial.steps == 3;
        PutBack(copied);
        SwitchToFiber(fiber);
        works = works && trial.steps == 2;
    }
    DeleteFiber(fiber);
    return works;
}
}

bool CanCopy()
{
    static const bool can = TryCopying();
    return can;
}

bool Copy(Handle context, const void* top, Copied& out)
{
    const std::uintptr_t base = FiberWord(context, kFiberStackBase), limit = FiberWord(context, kFiberStackLimit);
    const std::uintptr_t end = TopFor(context, top);
    out.context = context;
    out.from = FiberWord(context, kFiberRegisters + offsetof(CONTEXT, Rsp));
    if (out.from % sizeof(void*) != 0 || out.from < limit || out.from >= end || end > base) {
        return false;
    }
    const auto* const stack = reinterpret_cast<const unsigned char*>(out.from);
    out.stack.assign(stack, stack + (end - out.from));
    const auto* const registers = static_cast<const unsigned char*>(context) + kFiberRegisters;
    out.registers.assign(registers, registers + sizeof(CONTEXT));
    return true;
}

// The stack's committed part only ever grows, so the part that was in use is still there.
void PutBack(const Copied& copied)
{
    std::memcpy(reinterpret_cast<void*>(copied.from), copied.stack.data(), copied.stack.size());
    std::memcpy(static_cast<unsigned char*>(copied.context) + kFiberRegisters, copied.registers.data(), copied.registers.size());
}

namespace {
constexpr std::size_t kFirstRegister = offsetof(CONTEXT, Rax);
constexpr std::size_t kRegisters = 17;  // Rax to R15 and Rip, one after another
static_assert(offsetof(CONTEXT, Rip) == kFirstRegister + (kRegisters - 1) * sizeof(DWORD64));

const IMAGE_NT_HEADERS64* HeadersOf(const unsigned char* image)
{
    return reinterpret_cast<const IMAGE_NT_HEADERS64*>(image + reinterpret_cast<const IMAGE_DOS_HEADER*>(image)->e_lfanew);
}
}

std::vector<Place> Places()
{
    std::vector<Place> places;
    const auto add = [&](const char* name, const wchar_t* file) {
        const auto* const image = reinterpret_cast<const unsigned char*>(GetModuleHandleW(file));
        if (!image) {
            return;
        }
        const IMAGE_NT_HEADERS64* const headers = HeadersOf(image);
        places.push_back({name, reinterpret_cast<std::uintptr_t>(image), headers->OptionalHeader.SizeOfImage,
                          std::uint64_t(headers->FileHeader.TimeDateStamp) << 32 | headers->OptionalHeader.CheckSum});
    };
    add("program", nullptr);
    add("ntdll", L"ntdll.dll");
    add("kernel32", L"kernel32.dll");
    add("kernelbase", L"kernelbase.dll");

    // The block with the program's own variables of this thread, and Windows' description of the thread, which ends with its first pages.
    auto* const teb = reinterpret_cast<unsigned char*>(NtCurrentTeb());
    places.push_back({"thread", reinterpret_cast<std::uintptr_t>(teb), 0x2000, 0});
    const auto* const program = reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
    const IMAGE_DATA_DIRECTORY& at = HeadersOf(program)->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
    if (at.Size != 0) {
        const auto* const directory = reinterpret_cast<const IMAGE_TLS_DIRECTORY64*>(program + at.VirtualAddress);
        const DWORD index = *reinterpret_cast<const DWORD*>(static_cast<std::uintptr_t>(directory->AddressOfIndex));
        std::uintptr_t blocks = 0, block = 0;
        std::memcpy(&blocks, teb + 0x58, sizeof blocks);  // ThreadLocalStoragePointer, part of the ABI
        std::memcpy(&block, reinterpret_cast<const void*>(blocks + index * sizeof block), sizeof block);
        places.push_back({"thread variables", block, directory->EndAddressOfRawData - directory->StartAddressOfRawData + directory->SizeOfZeroFill, 0});
    }
    return places;
}

Place StackOf(Handle context)
{
    const std::uintptr_t limit = FiberWord(context, kFiberStackLimit);
    return {{}, limit, FiberWord(context, kFiberStackBase) - limit, 0};
}

bool CanPutMoved(const Copied& copied, Handle context, const void* top)
{
    const std::uintptr_t end = TopFor(context, top);
    return copied.registers.size() == sizeof(CONTEXT) && copied.stack.size() % sizeof(void*) == 0 && !copied.stack.empty() &&
           (end - (copied.from + copied.stack.size())) % 0x1000 == 0 && end <= FiberWord(context, kFiberStackBase) &&
           end - FiberWord(context, kFiberStackLimit) >= copied.stack.size();
}

void PutMoved(const Copied& copied, Handle context, const void* top, const std::vector<Move>& moves)
{
    const auto put = [&](unsigned char* to, const unsigned char* from, std::size_t words) {
        for (std::size_t i = 0; i < words; ++i) {
            std::uintptr_t word = 0;
            std::memcpy(&word, from + i * sizeof word, sizeof word);
            word = Moved(word, moves);
            std::memcpy(to + i * sizeof word, &word, sizeof word);
        }
    };
    put(reinterpret_cast<unsigned char*>(TopFor(context, top) - copied.stack.size()), copied.stack.data(), copied.stack.size() / sizeof(void*));
    unsigned char* const registers = static_cast<unsigned char*>(context) + kFiberRegisters;
    std::memcpy(registers, copied.registers.data(), copied.registers.size());
    put(registers + kFirstRegister, copied.registers.data() + kFirstRegister, kRegisters);
}

std::vector<std::uintptr_t> Strays(const Copied& copied, const std::vector<Place>& places)
{
    std::vector<std::uintptr_t> strays;
    const auto look = [&](const unsigned char* from, std::size_t words) {
        for (std::size_t i = 0; i < words; ++i) {
            std::uintptr_t word = 0;
            std::memcpy(&word, from + i * sizeof word, sizeof word);
            if (word < 0x100000000 || word >= 0x7FFFFFFF0000) {
                continue;
            }
            if (std::any_of(places.begin(), places.end(), [&](const Place& p) { return word - p.from < p.size; })) {
                continue;
            }
            MEMORY_BASIC_INFORMATION memory{};
            if (VirtualQuery(reinterpret_cast<const void*>(word), &memory, sizeof memory) != 0 && memory.State == MEM_COMMIT) {
                strays.push_back(word);
            }
        }
    };
    look(copied.stack.data(), copied.stack.size() / sizeof(void*));
    if (copied.registers.size() == sizeof(CONTEXT)) {
        look(copied.registers.data() + kFirstRegister, kRegisters);
    }
    return strays;
}

#define MKW_HOST_CONTEXT_COPIES 1
#endif

#elif defined(__APPLE__) && defined(__aarch64__)

namespace {
struct Context {
    void* savedStackPointer = nullptr;
    void* stack = nullptr;
    std::size_t stackSize = 0;
    std::uintptr_t limit = 0, base = 0;  // the part that can be used; the scheduler's is the thread's own, not in `stack`
};

// Guest scheduling is confined to the initialized main host thread. Keeping
// this as ordinary process state also avoids relying on Darwin TLS internals
// while executing on a manually managed stack.
Context* g_current = nullptr;
}

bool InitializeScheduler(Handle* scheduler)
{
    auto* context = new Context();
    context->base = reinterpret_cast<std::uintptr_t>(pthread_get_stackaddr_np(pthread_self()));
    context->limit = context->base - pthread_get_stacksize_np(pthread_self());
    g_current = context;
    *scheduler = context;
    return true;
}

void ShutdownScheduler(Handle scheduler)
{
    auto* context = static_cast<Context*>(scheduler);
    if (g_current == context) {
        g_current = nullptr;
    }
    delete context;
}

Handle Create(std::size_t stackSize, Entry entry, void* argument)
{
    auto* context = new Context();
    const std::size_t guardSize = static_cast<std::size_t>(getpagesize());
    const std::size_t totalSize = stackSize + guardSize;
    context->stack = mmap(nullptr, totalSize, PROT_READ | PROT_WRITE,
                          MAP_ANON | MAP_PRIVATE, -1, 0);
    if (context->stack == MAP_FAILED) {
        delete context;
        return nullptr;
    }
    // Fault on stack overflow instead of corrupting the preceding mapping.
    if (mprotect(context->stack, guardSize, PROT_NONE) != 0) {
        munmap(context->stack, totalSize);
        delete context;
        return nullptr;
    }
    context->stackSize = totalSize;
    context->base = reinterpret_cast<std::uintptr_t>(context->stack) + totalSize;
    context->limit = reinterpret_cast<std::uintptr_t>(context->stack) + guardSize;

    auto* stackTop = static_cast<char*>(context->stack) + totalSize;
    context->savedStackPointer = mkw_co_init(stackTop, entry, argument);
    return context;
}

void Destroy(Handle context)
{
    auto* nativeContext = static_cast<Context*>(context);
    if (!nativeContext) {
        return;
    }
    if (nativeContext->stack) {
        munmap(nativeContext->stack, nativeContext->stackSize);
    }
    delete nativeContext;
}

bool IsCurrent(Handle context)
{
    return context != nullptr && context == g_current;
}

void Switch(Handle target)
{
    auto* destination = static_cast<Context*>(target);
    Context* source = g_current;
    if (!destination || destination == source) {
        return;
    }

    // Whoever switches back sets g_current. Not from `source` here: a stack from another run may go on in another context.
    g_current = destination;
    mkw_co_switch(&destination->savedStackPointer, &source->savedStackPointer);
}

namespace {
// The end of the part that is copied, in whole words.
std::uintptr_t TopFor(const Context& context, const void* top)
{
    return top ? (reinterpret_cast<std::uintptr_t>(top) + sizeof(void*) - 1) & ~(sizeof(void*) - 1) : context.base;
}
}

// mkw_co_switch leaves the registers on the stack, so the stack and where it ends are all there is to a context. The floating-point mode
// is not among them; the callers put it back.
bool CanCopy() { return true; }

bool Copy(Handle handle, const void* top, Copied& out)
{
    auto* const context = static_cast<Context*>(handle);
    if (!context || context == g_current || !context->savedStackPointer) {
        return false;
    }
    const std::uintptr_t end = TopFor(*context, top);
    const auto from = reinterpret_cast<std::uintptr_t>(context->savedStackPointer);
    if (from % 16 != 0 || from < context->limit || from >= end || end > context->base) {
        return false;
    }
    out.context = handle;
    out.from = from;
    const auto* const stack = reinterpret_cast<const unsigned char*>(from);
    out.stack.assign(stack, stack + (end - from));
    out.registers.clear();
    return true;
}

void PutBack(const Copied& copied)
{
    std::memcpy(reinterpret_cast<void*>(copied.from), copied.stack.data(), copied.stack.size());
    static_cast<Context*>(copied.context)->savedStackPointer = reinterpret_cast<void*>(copied.from);
}

namespace {
// What mkw_co_switch (platform/macos/co_switch.S) stores last, at the saved stack pointer. x18 is the first word.
constexpr std::size_t kSwitchFrame = 240;

template <class Visit>
void EachCommand(const mach_header_64* image, Visit visit)
{
    const auto* command = reinterpret_cast<const load_command*>(image + 1);
    for (std::uint32_t i = 0; i < image->ncmds; ++i) {
        visit(command);
        command = reinterpret_cast<const load_command*>(reinterpret_cast<const unsigned char*>(command) + command->cmdsize);
    }
}

std::uint64_t StampOf(const unsigned char* uuid)
{
    std::uint64_t halves[2];
    std::memcpy(halves, uuid, sizeof halves);
    return halves[0] ^ halves[1] * 0x9E3779B97F4A7C15ull;
}

constexpr const char* kSystemLibraries[] = {"libc++.1.dylib",          "libc++abi.dylib",         "libsystem_c.dylib",
                                            "libsystem_kernel.dylib",  "libsystem_malloc.dylib",  "libsystem_platform.dylib",
                                            "libsystem_pthread.dylib", "libdyld.dylib"};

void AddLibrary(std::vector<Place>& places, const std::string& name, const mach_header_64* library, std::uintptr_t slide)
{
    const std::size_t first = places.size();
    std::uint64_t stamp = 0;
    EachCommand(library, [&](const load_command* command) {
        if (command->cmd == LC_UUID) {
            stamp = StampOf(reinterpret_cast<const uuid_command*>(command)->uuid);
        } else if (command->cmd == LC_SEGMENT_64) {
            const auto* const segment = reinterpret_cast<const segment_command_64*>(command);
            if (std::strcmp(segment->segname, SEG_LINKEDIT) != 0) {  // that one belongs to all libraries together
                places.push_back({name + " " + std::string(segment->segname, strnlen(segment->segname, sizeof segment->segname)),
                                  segment->vmaddr + slide, segment->vmsize, 0});
            }
        }
    });
    for (std::size_t i = first; i < places.size(); ++i) {
        places[i].stamp = stamp;
    }
}

// A thread-local variable in the program: dyld's function for it, given its descriptor, has its address. The words after the function
// are dyld's own and not the same in every macOS.
struct ThreadVariable {
    void* (*address)(ThreadVariable*);
    std::uint64_t words[2];
};
}

std::vector<Place> Places()
{
    std::vector<Place> places;
    const mach_header_64* program = nullptr;
    std::uintptr_t slide = 0;
    for (std::uint32_t i = 0; i < _dyld_image_count() && !program; ++i) {
        if (_dyld_get_image_header(i)->filetype == MH_EXECUTE) {
            program = reinterpret_cast<const mach_header_64*>(_dyld_get_image_header(i));
            slide = static_cast<std::uintptr_t>(_dyld_get_image_vmaddr_slide(i));
        }
    }
    if (!program) {
        return places;
    }

    Place image{"program", reinterpret_cast<std::uintptr_t>(program), 0, 0};
    std::uintptr_t variables = 0, variablesEnd = 0, firstByte = ~std::uintptr_t{0}, lastByte = 0;
    EachCommand(program, [&](const load_command* command) {
        if (command->cmd == LC_UUID) {
            image.stamp = StampOf(reinterpret_cast<const uuid_command*>(command)->uuid);
        } else if (command->cmd == LC_SEGMENT_64) {
            const auto* const segment = reinterpret_cast<const segment_command_64*>(command);
            if (std::strcmp(segment->segname, SEG_PAGEZERO) == 0) {
                return;
            }
            image.size = std::max<std::uint64_t>(image.size, segment->vmaddr + segment->vmsize + slide - image.from);
            const auto* const sections = reinterpret_cast<const section_64*>(segment + 1);
            for (std::uint32_t i = 0; i < segment->nsects; ++i) {
                const section_64& section = sections[i];
                const std::uint32_t type = section.flags & SECTION_TYPE;
                if (type == S_THREAD_LOCAL_VARIABLES) {
                    variables = section.addr + slide;
                    variablesEnd = variables + section.size;
                } else if (type == S_THREAD_LOCAL_REGULAR || type == S_THREAD_LOCAL_ZEROFILL) {
                    firstByte = std::min<std::uintptr_t>(firstByte, section.addr);
                    lastByte = std::max<std::uintptr_t>(lastByte, section.addr + section.size);
                }
            }
        }
    });
    places.push_back(std::move(image));

    // The system's libraries that a stack may name, piece by piece. All of them are in one block of 7 GB near 0x180000000, but as a whole
    // it cannot be a place: two 32-bit values next to each other, such as 2 and 3, would be an address in it, and be changed after the
    // Mac was started again.
    for (std::uint32_t i = 0; i < _dyld_image_count(); ++i) {
        const char* const path = _dyld_get_image_name(i);
        const char* const slash = path ? std::strrchr(path, '/') : nullptr;
        const std::string name = slash ? slash + 1 : "";
        if (std::find(std::begin(kSystemLibraries), std::end(kSystemLibraries), name) != std::end(kSystemLibraries)) {
            AddLibrary(places, name, reinterpret_cast<const mach_header_64*>(_dyld_get_image_header(i)),
                       static_cast<std::uintptr_t>(_dyld_get_image_vmaddr_slide(i)));
        }
    }

    // The program's variables of this thread are one block, in the order of the sections, and the first of them is at its beginning.
    std::uintptr_t block = ~std::uintptr_t{0};
    for (auto* v = reinterpret_cast<ThreadVariable*>(variables); reinterpret_cast<std::uintptr_t>(v + 1) <= variablesEnd; ++v) {
        block = std::min(block, reinterpret_cast<std::uintptr_t>(v->address(v)));
    }
    if (lastByte > firstByte && block != ~std::uintptr_t{0}) {
        places.push_back({"thread variables", block, lastByte - firstByte, 0});
    }
    // No address, but every function that goes on has to find this run's.
    places.push_back({"guard", __stack_chk_guard, 1, 0});
    return places;
}

Place StackOf(Handle handle)
{
    const Context& context = *static_cast<const Context*>(handle);
    return {{}, context.limit, context.base - context.limit, 0};
}

bool CanPutMoved(const Copied& copied, Handle handle, const void* top)
{
    const Context& context = *static_cast<const Context*>(handle);
    const std::uintptr_t end = TopFor(context, top);
    return copied.registers.empty() && copied.stack.size() % sizeof(void*) == 0 && copied.stack.size() >= kSwitchFrame &&
           (end - (copied.from + copied.stack.size())) % 0x1000 == 0 && end <= context.base && end > context.limit &&
           end - context.limit >= copied.stack.size();
}

void PutMoved(const Copied& copied, Handle handle, const void* top, const std::vector<Move>& moves)
{
    auto* const context = static_cast<Context*>(handle);
    auto* const to = reinterpret_cast<unsigned char*>(TopFor(*context, top) - copied.stack.size());
    for (std::size_t i = 0; i < copied.stack.size(); i += sizeof(std::uintptr_t)) {
        std::uintptr_t word = 0;
        std::memcpy(&word, copied.stack.data() + i, sizeof word);
        word = Moved(word, moves);
        std::memcpy(to + i, &word, sizeof word);
    }
    // x18 is the system's and may be another one in this run.
    std::uintptr_t platform = 0;
    __asm__("mov %0, x18" : "=r"(platform));
    std::memcpy(to, &platform, sizeof platform);
    context->savedStackPointer = to;
}

std::vector<std::uintptr_t> Strays(const Copied& copied, const std::vector<Place>& places)
{
    std::vector<std::uintptr_t> strays;
    for (std::size_t i = sizeof(std::uintptr_t); i + sizeof(std::uintptr_t) <= copied.stack.size(); i += sizeof(std::uintptr_t)) {
        std::uintptr_t word = 0;
        std::memcpy(&word, copied.stack.data() + i, sizeof word);
        if (word < 0x100000000 || word >= MACH_VM_MAX_ADDRESS) {
            continue;
        }
        if (std::any_of(places.begin(), places.end(), [&](const Place& p) { return word - p.from < p.size; })) {
            continue;
        }
        mach_vm_address_t from = word;
        mach_vm_size_t size = 0;
        vm_region_basic_info_data_64_t info{};
        mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
        mach_port_t object = MACH_PORT_NULL;
        if (mach_vm_region(mach_task_self(), &from, &size, VM_REGION_BASIC_INFO_64, reinterpret_cast<vm_region_info_t>(&info), &count,
                           &object) == KERN_SUCCESS && from <= word && info.protection != VM_PROT_NONE) {
            strays.push_back(word);
        }
    }
    return strays;
}

#define MKW_HOST_CONTEXT_COPIES 1

#elif defined(__linux__) || (defined(__APPLE__) && defined(__x86_64__))

namespace {
struct Context {
    cothread_t native = nullptr;
    Entry entry = nullptr;
    void* argument = nullptr;
    bool ownsNative = false;
};

thread_local Context* g_current = nullptr;
thread_local std::unordered_map<cothread_t, Context*> g_contexts;

void ContextEntry()
{
    const auto found = g_contexts.find(co_active());
    if (found == g_contexts.end() || !found->second || !found->second->entry) {
        std::abort();
    }

    Context* context = found->second;
    g_current = context;
    context->entry(context->argument);

    // A guest fiber must return through FiberProc's scheduler handoff. There
    // is no valid native caller to return to from libco's entry trampoline.
    std::abort();
}
} // namespace

bool InitializeScheduler(Handle* scheduler)
{
    auto* context = new Context();
    context->native = co_active();
    if (!context->native) {
        delete context;
        return false;
    }

    g_current = context;
    g_contexts.emplace(context->native, context);
    *scheduler = context;
    return true;
}

void ShutdownScheduler(Handle scheduler)
{
    auto* context = static_cast<Context*>(scheduler);
    if (!context) {
        return;
    }

    g_contexts.erase(context->native);
    if (g_current == context) {
        g_current = nullptr;
    }
    delete context;
}

Handle Create(std::size_t stackSize, Entry entry, void* argument)
{
    auto* context = new Context();
    context->entry = entry;
    context->argument = argument;
    context->native = co_create(static_cast<unsigned int>(stackSize), ContextEntry);
    context->ownsNative = context->native != nullptr;
    if (!context->native) {
        delete context;
        return nullptr;
    }

    g_contexts.emplace(context->native, context);
    return context;
}

void Destroy(Handle context)
{
    auto* nativeContext = static_cast<Context*>(context);
    if (!nativeContext) {
        return;
    }

    g_contexts.erase(nativeContext->native);
    if (nativeContext->ownsNative) {
        co_delete(nativeContext->native);
    }
    delete nativeContext;
}

bool IsCurrent(Handle context)
{
    return context != nullptr && context == g_current;
}

void Switch(Handle target)
{
    auto* destination = static_cast<Context*>(target);
    Context* source = g_current;
    if (!destination || destination == source) {
        return;
    }

    g_current = destination;
    co_switch(destination->native);
    g_current = source;
}

#endif

std::vector<Move> MovesBetween(const std::vector<Place>& before, const std::vector<Place>& now)
{
    std::vector<Move> moves;
    for (const Place& old : before) {
        const auto same = std::find_if(now.begin(), now.end(), [&](const Place& p) { return p.name == old.name && p.stamp == old.stamp; });
        // Stacks grow down, so theirs are counted from the end. Everything else has to be as large as it was.
        const bool stack = old.name.rfind("stack ", 0) == 0;
        if (same == now.end() || (!stack && same->size != old.size)) {
            continue;
        }
        moves.push_back({old.from, old.size, stack ? (same->from + same->size) - (old.from + old.size) : same->from - old.from});
    }
    return moves;
}

std::uintptr_t Moved(std::uintptr_t address, const std::vector<Move>& moves)
{
    for (const Move& move : moves) {
        if (address - move.from < move.size) {
            return address + move.by;
        }
    }
    return address;
}

#if !defined(MKW_HOST_CONTEXT_COPIES)
// Not written for this system yet.
bool CanCopy() { return false; }
bool Copy(Handle, const void*, Copied&) { return false; }
void PutBack(const Copied&) {}
std::vector<Place> Places() { return {}; }
Place StackOf(Handle) { return {}; }
bool CanPutMoved(const Copied&, Handle, const void*) { return false; }
void PutMoved(const Copied&, Handle, const void*, const std::vector<Move>&) {}
std::vector<std::uintptr_t> Strays(const Copied&, const std::vector<Place>&) { return {}; }
#endif

} // namespace HostContext
