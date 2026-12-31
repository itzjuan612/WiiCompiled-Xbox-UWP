#pragma once

// mkw100: save states (hle/save_state.cpp). F5 keeps the race as it is, F8 goes back to there: offline, in the race that runs, and only
// while the game does. F6 and the automatic saves write it to a file, from which this build of the game goes on after a restart
// (hle/save_state_disk.h).
//
// Most of a race is in the guest's memory, which is kept whole. What this runtime remembers of a race in variables of its own has to be
// named, next to the variables:
//
//   MKW_SAVE_STATE(g_knockout, g_knockoutOrder);
//
// Anything that can be copied will do, atomics and containers too. Settings, caches that check themselves, logs and counters for the log
// stay out. A test run lists what changed and was not named (MKW100_TEST_SAVE_STATE_CHECK).
//
// For the file every type has to be written as bytes. Plain ones, the containers and std::chrono::steady_clock's time points work by
// themselves. A struct with one of the latter two in it lists its members, inside of it: MKW_SAVE_STATE_FIELDS(a, b, c). There must be no
// pointers: nothing is where it was after a restart.

#include <array>
#include <atomic>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace SaveState {

namespace Detail {

template <class T> struct Copier {
    using Kept = T;
    static void Take(const T& variable, Kept& kept) { kept = variable; }
    static void Put(T& variable, const Kept& kept) { variable = kept; }
};
template <class T> struct Copier<std::atomic<T>> {
    using Kept = T;
    static void Take(const std::atomic<T>& variable, Kept& kept) { kept = variable.load(); }
    static void Put(std::atomic<T>& variable, const Kept& kept) { variable.store(kept); }
};
template <class Array, class T, std::size_t N> struct ArrayCopier {
    using Kept = std::array<typename Copier<T>::Kept, N>;
    static void Take(const Array& variable, Kept& kept) { for (std::size_t i = 0; i < N; ++i) Copier<T>::Take(variable[i], kept[i]); }
    static void Put(Array& variable, const Kept& kept) { for (std::size_t i = 0; i < N; ++i) Copier<T>::Put(variable[i], kept[i]); }
};
template <class T, std::size_t N> struct Copier<T[N]> : ArrayCopier<T[N], T, N> {};
template <class T, std::size_t N> struct Copier<std::array<T, N>> : ArrayCopier<std::array<T, N>, T, N> {};

template <class T> std::shared_ptr<void> Take(const void* variable) {
    auto kept = std::make_shared<typename Copier<T>::Kept>();
    Copier<T>::Take(*static_cast<const T*>(variable), *kept);
    return kept;
}
template <class T> void Put(void* variable, const void* kept) {
    Copier<T>::Put(*static_cast<T*>(variable), *static_cast<const typename Copier<T>::Kept*>(kept));
}

// --- As bytes

struct Out {
    std::vector<std::uint8_t> bytes;
    void Raw(const void* from, std::size_t size) {
        if (size == 0) return;
        const auto* const start = static_cast<const std::uint8_t*>(from);
        bytes.insert(bytes.end(), start, start + size);
    }
};
struct In {
    const std::uint8_t* at = nullptr;
    std::size_t left = 0;
    bool good = true;  // false once something did not fit; what was read since is worthless
    void Raw(void* to, std::size_t size) {
        if (size > left) good = false;
        if (!good || size == 0) return;
        std::memcpy(to, at, size);
        at += size;
        left -= size;
    }
};

using Time = std::chrono::steady_clock::time_point;
constexpr std::int64_t kNoTime = INT64_MIN;

struct AnyFields { template <class... T> void operator()(T&...) const {} };
template <class T> concept Fielded = requires(T& value) { value.SaveStateFields(AnyFields{}); };
template <class T> struct IsAtomic : std::false_type {};
template <class T> struct IsAtomic<std::atomic<T>> : std::true_type {};
template <class T> struct IsArray : std::is_array<T> {};
template <class T, std::size_t N> struct IsArray<std::array<T, N>> : std::true_type {};
template <class T> struct IsTuple : std::false_type {};
template <class A, class B> struct IsTuple<std::pair<A, B>> : std::true_type {};
template <class... T> struct IsTuple<std::tuple<T...>> : std::true_type {};
// Its bytes are all of it.
template <class T>
struct IsPlain : std::bool_constant<std::is_trivially_copyable_v<T> && !std::is_pointer_v<T> && !std::is_same_v<T, Time> && !Fielded<T> && !IsAtomic<T>::value> {};
template <class T, std::size_t N> struct IsPlain<T[N]> : IsPlain<T> {};
template <class T, std::size_t N> struct IsPlain<std::array<T, N>> : IsPlain<T> {};
// What a container is read into, one after another: a map's keys are const.
template <class T> struct Element { using Type = T; };
template <class K, class V> struct Element<std::pair<const K, V>> { using Type = std::pair<K, V>; };
template <class C>
concept InOneRow = IsPlain<typename C::value_type>::value && requires(const C& c) { { c.data() } -> std::convertible_to<const typename C::value_type*>; };

template <class T> void Write(Out& out, const T& value) {
    if constexpr (IsPlain<T>::value) {
        out.Raw(&value, sizeof value);
    } else if constexpr (Fielded<T>) {
        const_cast<T&>(value).SaveStateFields([&](auto&... field) { (Write(out, field), ...); });
    } else if constexpr (std::is_same_v<T, Time>) {  // how far from now; some are zero for "none"
        const std::int64_t away = value == Time{} ? kNoTime : std::int64_t((value - std::chrono::steady_clock::now()).count());
        out.Raw(&away, sizeof away);
    } else if constexpr (IsAtomic<T>::value) {
        Write(out, value.load());
    } else if constexpr (IsArray<T>::value) {
        for (const auto& one : value) Write(out, one);
    } else if constexpr (IsTuple<T>::value) {
        std::apply([&](const auto&... one) { (Write(out, one), ...); }, value);
    } else {
        static_assert(requires { value.size(); value.begin(); }, "save states: this type needs MKW_SAVE_STATE_FIELDS, and no pointers");
        const std::uint64_t count = value.size();
        out.Raw(&count, sizeof count);
        if constexpr (InOneRow<T>) {
            out.Raw(value.data(), std::size_t(count) * sizeof(typename T::value_type));
        } else {
            for (auto one = value.begin(); one != value.end(); ++one) {
                const typename T::value_type& element = *one;
                Write(out, element);
            }
        }
    }
}

template <class T> void Read(In& in, T& value) {
    if constexpr (IsPlain<T>::value) {
        in.Raw(&value, sizeof value);
    } else if constexpr (Fielded<T>) {
        value.SaveStateFields([&](auto&... field) { (Read(in, field), ...); });
    } else if constexpr (std::is_same_v<T, Time>) {
        std::int64_t away = kNoTime;
        in.Raw(&away, sizeof away);
        value = away == kNoTime ? Time{} : std::chrono::steady_clock::now() + std::chrono::steady_clock::duration(away);
    } else if constexpr (IsAtomic<T>::value) {
        typename T::value_type plain{};
        Read(in, plain);
        value.store(plain);
    } else if constexpr (IsArray<T>::value) {
        for (auto& one : value) Read(in, one);
    } else if constexpr (IsTuple<T>::value) {
        std::apply([&](auto&... one) { (Read(in, one), ...); }, value);
    } else {
        std::uint64_t count = 0;
        in.Raw(&count, sizeof count);
        value.clear();
        if (!in.good || count > in.left) {  // an element takes at least a byte
            in.good = false;
            return;
        }
        if constexpr (InOneRow<T>) {
            if (count > in.left / sizeof(typename T::value_type)) {
                in.good = false;
                return;
            }
            value.resize(std::size_t(count));
            in.Raw(value.data(), std::size_t(count) * sizeof(typename T::value_type));
        } else {
            for (std::uint64_t i = 0; i < count && in.good; ++i) {
                typename Element<typename T::value_type>::Type element{};
                Read(in, element);
                value.insert(value.end(), std::move(element));
            }
        }
    }
}

template <class T> void WriteAt(Out& out, const void* variable) { Write(out, *static_cast<const T*>(variable)); }
template <class T> void ReadAt(In& in, void* variable) { Read(in, *static_cast<T*>(variable)); }

struct Variable {
    const char* file;
    const char* names;  // all of its line
    void* address;
    std::size_t size;
    std::shared_ptr<void> (*take)(const void*);
    void (*put)(void*, const void*);
    void (*write)(Out&, const void*);
    void (*read)(In&, void*);
    std::shared_ptr<void> first;  // of a function's own variable: as it began, for a state from before that
};
void Add(Variable variable);
void AddKept(Variable variable);  // where a part keeps what it saved

struct Keep {
    template <class... T> Keep(const char* file, const char* names, T&... variables) {
        (Add({file, names, &variables, sizeof(T), &Take<T>, &Put<T>, &WriteAt<T>, &ReadAt<T>, nullptr}), ...);
    }
};
struct KeepKept {
    template <class... T> KeepKept(const char* file, const char* names, T&... variables) {
        (AddKept({file, names, &variables, sizeof(T), &Take<T>, &Put<T>, &WriteAt<T>, &ReadAt<T>, nullptr}), ...);
    }
};
struct KeepOwn {
    template <class... T> KeepOwn(const char* file, const char* names, T&... variables) {
        (Add({file, names, &variables, sizeof(T), &Take<T>, &Put<T>, &WriteAt<T>, &ReadAt<T>, Take<T>(&variables)}), ...);
    }
};

} // namespace Detail

// What copying alone does not do. All on the game's thread, with the threads that draw, mix the sound and run karts at rest.
struct Part {
    const char* name;
    const char* (*busy)();  // why no state can be kept or put back at this moment, or null; may be left out
    void (*save)();
    void (*load)();         // after all variables are back
};
// What `save` fills and `load` reads is named too, for the file: MKW_SAVE_STATE_KEPT(g_viKept).
struct KeepPart {
    explicit KeepPart(const Part& part);
};

// A race step is done, and the game leaves the race (race_oracle.cpp).
void RaceFrame(std::uint32_t raceinfo);
void RaceLeft();
// Tests: the race step just done and the hash of all steps so far (race_oracle.cpp).
void TestFrame(std::uint32_t frame, std::uint64_t trajectory);

// The keys, and the line on the screen that says what came of it (settings_overlay.cpp).
void HandleKey(std::uint32_t scancode, bool down);
void DrawHud();

// --- States in files (hle/save_state_disk.h)

// An option the race was started with. It goes into the file, so that the race can be started like that again (main.cpp).
void RememberArgument(std::string_view argument);
// --continue-race[=<file>]: goes on from the file, or from the newest one of this build. Returns the options that start its race; once
// that runs, the state is put over it. Throws with a sentence for the player if the file does not fit.
std::vector<std::string> Continue(std::string_view file);
// Writes the race that runs to a file as soon as it can be done. For the settings page; F6 does the same.
void SaveToDisk();
// Where the files go: [save_states] folder, or SaveStates in the user data folder.
std::filesystem::path Folder();

} // namespace SaveState

#define MKW_SAVE_STATE_JOIN2(a, b) a##b
#define MKW_SAVE_STATE_JOIN(a, b) MKW_SAVE_STATE_JOIN2(a, b)
#define MKW_SAVE_STATE(...) \
    [[maybe_unused]] static const SaveState::Detail::Keep MKW_SAVE_STATE_JOIN(kSaveState, __COUNTER__)(__FILE__, #__VA_ARGS__, __VA_ARGS__)
// The same for a function's own static variables, right after them.
#define MKW_SAVE_STATE_OWN(...) \
    [[maybe_unused]] static const SaveState::Detail::KeepOwn MKW_SAVE_STATE_JOIN(kSaveState, __COUNTER__)(__FILE__, #__VA_ARGS__, __VA_ARGS__)
#define MKW_SAVE_STATE_KEPT(...) \
    [[maybe_unused]] static const SaveState::Detail::KeepKept MKW_SAVE_STATE_JOIN(kSaveState, __COUNTER__)(__FILE__, #__VA_ARGS__, __VA_ARGS__)
// In a struct that is not just bytes: all of its members.
#define MKW_SAVE_STATE_FIELDS(...) \
    template <class SaveStateSee> void SaveStateFields(SaveStateSee&& see) { see(__VA_ARGS__); }
#define MKW_SAVE_STATE_PART(...) \
    [[maybe_unused]] static const SaveState::KeepPart MKW_SAVE_STATE_JOIN(kSaveState, __COUNTER__)(SaveState::Part{__VA_ARGS__})
