// mkw100: the file of a save state (save_state_disk.h).
//
//   4096 bytes   Header; written last, so a file without it is not complete
//   About        what it is of
//   the rest     as save_state.cpp writes and reads it
//
// Filled up with zeros to whole 4096 bytes: it is written past the system's cache, which would otherwise take as much memory as the file has.

#include "save_state_disk.h"

#include "runtime_config.h"
#include "runtime_log.h"
#include "save_state.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <system_error>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <cerrno>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

#if defined(_WIN32) && WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP)
#define MKW100_STATE_WIN32_DESKTOP 1
#endif

namespace {

constexpr size_t kStatePiece = size_t(4) << 20;
constexpr size_t kStateHeaderSize = 4096;
constexpr uint64_t kStateSpaceLeft = uint64_t(1) << 30;  // stays free on the drive
constexpr char kStateMagic[8] = {'M', 'K', 'W', '1', '0', '0', 'S', 'T'};
constexpr uint32_t kStateVersion = 2;  // 2: 1.2.0, with karts that are drawn together
constexpr const char* kStateEnding = ".mkwstate";
constexpr const char* kStateBefore = " (before)";
constexpr const char* kStateAutomatic = " auto";

struct StateHeader {
    char magic[8];
    uint32_t version;
    uint32_t aboutSize;
    uint64_t size;  // of the content, without the header and the zeros at the end
    uint64_t sum;
};

// Over whole pieces; the last one is filled up with zeros.
uint64_t StateSum(uint64_t sum, const uint8_t* piece, size_t size) {
    constexpr uint64_t kOdd = 0x9E3779B97F4A7C15ull;
    uint64_t lanes[4] = {sum ^ 1, sum ^ 2, sum ^ 3, sum ^ 4};
    for (size_t i = 0; i + 32 <= size; i += 32) {
        for (size_t lane = 0; lane < 4; ++lane) {
            uint64_t word = 0;
            std::memcpy(&word, piece + i + lane * 8, 8);
            lanes[lane] = (lanes[lane] ^ word) * kOdd;
            lanes[lane] ^= lanes[lane] >> 32;
        }
    }
    for (const uint64_t lane : lanes) {
        sum = (sum ^ lane) * kOdd;
        sum ^= sum >> 29;
    }
    return sum;
}

size_t StateWhole(size_t size) { return (size + 4095) & ~size_t(4095); }

// A file that is read or written in whole pieces, and the memory for one.
class StateFile {
public:
    ~StateFile() { Close(); }

#if defined(MKW100_STATE_WIN32_DESKTOP)
    bool Open(const std::filesystem::path& path, bool write) {
        piece = static_cast<uint8_t*>(VirtualAlloc(nullptr, kStatePiece, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (piece == nullptr) return false;
        handle_ = CreateFileW(path.c_str(), write ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ, FILE_SHARE_READ, nullptr,
                              write ? CREATE_ALWAYS : OPEN_EXISTING, FILE_FLAG_NO_BUFFERING | (write ? FILE_FLAG_WRITE_THROUGH : FILE_FLAG_SEQUENTIAL_SCAN), nullptr);
        return handle_ != INVALID_HANDLE_VALUE;
    }
    bool Write(size_t size) {
        DWORD done = 0;
        return WriteFile(handle_, piece, DWORD(size), &done, nullptr) && done == size;
    }
    // Up to a whole piece; fewer at the end of the file.
    bool Read(size_t& size) {
        DWORD done = 0;
        if (!ReadFile(handle_, piece, DWORD(kStatePiece), &done, nullptr)) return false;
        size = done;
        return true;
    }
    bool Go(uint64_t to) {
        LARGE_INTEGER place{};
        place.QuadPart = LONGLONG(to);
        return SetFilePointerEx(handle_, place, nullptr, FILE_BEGIN) != 0;
    }
    bool ToDisk() { return FlushFileBuffers(handle_) != 0; }
    void Close() {
        if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
        handle_ = INVALID_HANDLE_VALUE;
        if (piece != nullptr) VirtualFree(piece, 0, MEM_RELEASE);
        piece = nullptr;
    }
    uint8_t* piece = nullptr;

private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
#elif defined(_WIN32)
    // UWP AppContainer: CreateFileW and the Win32 unbuffered helpers are not
    // exported; stdio works on the app's own folders and keeps the same format.
    bool Open(const std::filesystem::path& path, bool write) {
        piece = static_cast<uint8_t*>(VirtualAlloc(nullptr, kStatePiece, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (piece == nullptr) return false;
        FILE* file = nullptr;
        if (_wfopen_s(&file, path.c_str(), write ? L"wb" : L"rb") != 0 || file == nullptr) return false;
        file_ = file;
        return true;
    }
    bool Write(size_t size) { return std::fwrite(piece, 1, size, file_) == size; }
    bool Read(size_t& size) {
        size = std::fread(piece, 1, kStatePiece, file_);
        return !std::ferror(file_);
    }
    bool Go(uint64_t to) { return _fseeki64(file_, static_cast<__int64>(to), SEEK_SET) == 0; }
    bool ToDisk() { return std::fflush(file_) == 0; }
    void Close() {
        if (file_ != nullptr) std::fclose(file_);
        file_ = nullptr;
        if (piece != nullptr) VirtualFree(piece, 0, MEM_RELEASE);
        piece = nullptr;
    }
    uint8_t* piece = nullptr;

private:
    FILE* file_ = nullptr;
#elif defined(__APPLE__)
    bool Open(const std::filesystem::path& path, bool write) {
        void* const memory = mmap(nullptr, kStatePiece, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (memory == MAP_FAILED) return false;
        piece = static_cast<uint8_t*>(memory);
        file_ = open(path.c_str(), (write ? O_RDWR | O_CREAT | O_TRUNC : O_RDONLY) | O_CLOEXEC, 0644);
        if (file_ < 0) return false;
        fcntl(file_, F_NOCACHE, 1);  // only slower without it
        return true;
    }
    bool Write(size_t size) {
        for (size_t done = 0; done < size;) {
            const ssize_t now = write(file_, piece + done, size - done);
            if (now < 0 && errno == EINTR) continue;
            if (now <= 0) return false;
            done += size_t(now);
        }
        return true;
    }
    // Up to a whole piece; fewer at the end of the file.
    bool Read(size_t& size) {
        for (size = 0; size < kStatePiece;) {
            const ssize_t now = read(file_, piece + size, kStatePiece - size);
            if (now < 0 && errno == EINTR) continue;
            if (now < 0) return false;
            if (now == 0) break;
            size += size_t(now);
        }
        return true;
    }
    bool Go(uint64_t to) { return lseek(file_, off_t(to), SEEK_SET) == off_t(to); }
    // fsync alone leaves it in the drive's own cache. Not every drive (a network folder) knows F_FULLFSYNC.
    bool ToDisk() {
        if (fcntl(file_, F_FULLFSYNC) == 0) return true;
        return (errno == ENOTSUP || errno == EINVAL || errno == ENOTTY) && fsync(file_) == 0;
    }
    void Close() {
        if (file_ >= 0) close(file_);
        file_ = -1;
        if (piece != nullptr) munmap(piece, kStatePiece);
        piece = nullptr;
    }
    uint8_t* piece = nullptr;

private:
    int file_ = -1;
#else
    // Save states are not written to files on the other systems yet.
    bool Open(const std::filesystem::path&, bool) { return false; }
    bool Write(size_t) { return false; }
    bool Read(size_t&) { return false; }
    bool Go(uint64_t) { return false; }
    bool ToDisk() { return false; }
    void Close() {}
    uint8_t* piece = nullptr;
#endif
};

std::filesystem::path StatePath(const std::filesystem::path& folder, const std::string& race, bool automatic, const char* more) {
    return folder / RuntimeConfigFile::PathFromUtf8(race + (automatic ? kStateAutomatic : "") + more + kStateEnding);
}

} // namespace

struct SaveStateDisk::Writer::File : StateFile {};
struct SaveStateDisk::Reader::File : StateFile {};

uint64_t SaveStateDisk::ThisBuild() {
#if defined(_WIN32) || defined(__APPLE__)
    static const uint64_t build = [] {
#if defined(_WIN32)
        std::wstring path(32768, L'\0');
        path.resize(GetModuleFileNameW(nullptr, path.data(), DWORD(path.size())));
#else
        uint32_t size = 0;
        _NSGetExecutablePath(nullptr, &size);  // how long it is
        std::string path(size, '\0');
        if (_NSGetExecutablePath(path.data(), &size) != 0) return uint64_t(0);
        path.resize(std::strlen(path.c_str()));
#endif
        StateFile file;
        if (path.empty() || !file.Open(path, false)) return uint64_t(0);
        uint64_t sum = kStateVersion;
        for (size_t size = 0; file.Read(size) && size != 0;) {
            if (size < kStatePiece) std::memset(file.piece + size, 0, StateWhole(size) - size);
            sum = StateSum(sum + size, file.piece, StateWhole(size));
        }
        return sum;
    }();
    return build;
#else
    return 0;
#endif
}

// --- Writing

SaveStateDisk::Writer::Writer() : file_(std::make_unique<File>()) {}

SaveStateDisk::Writer::~Writer() {
    file_->Close();
    std::error_code ignored;
    if (!part_.empty()) std::filesystem::remove(part_, ignored);
}

void SaveStateDisk::Writer::Fail(const char* what) {
    if (!error_.empty()) return;
#if defined(MKW100_STATE_WIN32_DESKTOP)
    const DWORD code = GetLastError();
    error_ = code == ERROR_DISK_FULL ? std::string("the drive is full") : std::string(what) + " (error " + std::to_string(code) + ")";
#elif defined(_WIN32)
    const int code = errno;
    error_ = code == ENOSPC ? std::string("the drive is full") : std::string(what) + " (error " + std::to_string(code) + ")";
#elif defined(__APPLE__)
    const int code = errno;
    error_ = code == ENOSPC ? std::string("the drive is full") : std::string(what) + " (error " + std::to_string(code) + ")";
#else
    error_ = what;
#endif
}

bool SaveStateDisk::Writer::Open(const std::filesystem::path& folder, const About& about, uint64_t size) {
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    if (error) {
        error_ = "the folder for save states could not be made";
        return false;
    }
    const auto space = std::filesystem::space(folder, error);
    if (!error && space.available < size + kStateSpaceLeft) {
        error_ = "the drive has too little room: " + std::to_string((size + kStateSpaceLeft) >> 20) + " MB are needed";
        return false;
    }
    path_ = StatePath(folder, about.race, about.automatic, "");
    before_ = StatePath(folder, about.race, about.automatic, kStateBefore);
    std::filesystem::path part = path_;
    part += ".part";
    if (!file_->Open(part, true)) {
        Fail("the file could not be made");
        return false;
    }
    part_ = part;
    std::memset(file_->piece, 0, kStateHeaderSize);
    if (!file_->Write(kStateHeaderSize)) Fail("writing");
    SaveState::Detail::Out out;
    SaveState::Detail::Write(out, about);
    aboutSize_ = out.bytes.size();
    Bytes(out.bytes.data(), out.bytes.size());
    return error_.empty();
}

void SaveStateDisk::Writer::Bytes(const void* from, size_t size) {
    const auto* bytes = static_cast<const uint8_t*>(from);
    while (size != 0 && error_.empty()) {
        const size_t now = std::min(size, kStatePiece - filled_);
        std::memcpy(file_->piece + filled_, bytes, now);
        filled_ += now;
        size_ += now;
        bytes += now;
        size -= now;
        if (filled_ == kStatePiece) Flush();
    }
}

void SaveStateDisk::Writer::Block(const std::vector<uint8_t>& bytes) {
    const uint64_t size = bytes.size();
    Bytes(&size, sizeof size);
    Bytes(bytes.data(), bytes.size());
}

void SaveStateDisk::Writer::Flush() {
    if (filled_ == 0 || !error_.empty()) return;
    const size_t whole = StateWhole(filled_);
    std::memset(file_->piece + filled_, 0, whole - filled_);
    sum_ = StateSum(sum_, file_->piece, whole);
    if (!file_->Write(whole)) Fail("writing");
    filled_ = 0;
}

bool SaveStateDisk::Writer::Finish() {
    Flush();
    if (error_.empty() && !file_->ToDisk()) Fail("writing");
    if (error_.empty()) {
        StateHeader header{};
        std::memcpy(header.magic, kStateMagic, sizeof header.magic);
        header.version = kStateVersion;
        header.aboutSize = uint32_t(aboutSize_);
        header.size = size_;
        header.sum = sum_;
        std::memset(file_->piece, 0, kStateHeaderSize);
        std::memcpy(file_->piece, &header, sizeof header);
        if (!file_->Go(0) || !file_->Write(kStateHeaderSize) || !file_->ToDisk()) Fail("writing");
    }
    file_->Close();
    if (!error_.empty()) return false;
    // At every moment in between one of the three names has a complete file.
#if defined(MKW100_STATE_WIN32_DESKTOP)
    if (GetFileAttributesW(path_.c_str()) != INVALID_FILE_ATTRIBUTES && !MoveFileExW(path_.c_str(), before_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        Fail("the last file could not be renamed");
        return false;
    }
    if (!MoveFileExW(part_.c_str(), path_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        Fail("the file could not be renamed");
        part_.clear();  // it is complete: it stays under that name, and Files finds it
        return false;
    }
#elif defined(_WIN32)
    {
        std::error_code error;
        if (std::filesystem::exists(path_, error) && !error) {
            std::filesystem::remove(before_, error);
            error.clear();
            std::filesystem::rename(path_, before_, error);
            if (error) {
                Fail("the last file could not be renamed");
                return false;
            }
        }
        error.clear();
        std::filesystem::rename(part_, path_, error);
        if (error) {
            Fail("the file could not be renamed");
            part_.clear();  // it is complete: it stays under that name, and Files finds it
            return false;
        }
    }
#elif defined(__APPLE__)
    if (rename(path_.c_str(), before_.c_str()) != 0 && errno != ENOENT) {
        Fail("the last file could not be renamed");
        return false;
    }
    if (rename(part_.c_str(), path_.c_str()) != 0) {
        Fail("the file could not be renamed");
        part_.clear();  // as above
        return false;
    }
    // The new names on the drive, too.
    if (const int folder = open(path_.parent_path().c_str(), O_RDONLY | O_CLOEXEC); folder >= 0) {
        fsync(folder);
        close(folder);
    }
#endif
    part_.clear();
    return true;
}

// --- Reading

SaveStateDisk::Reader::Reader() : file_(std::make_unique<File>()) {}
SaveStateDisk::Reader::~Reader() = default;

bool SaveStateDisk::Reader::Start() {
    read_ = 0;
    at_ = filled_ = 0;
    if (file_->Go(kStateHeaderSize)) return true;
    error_ = "the file cannot be read";
    return false;
}

bool SaveStateDisk::Reader::Fill() {
    size_t size = 0;
    if (!file_->Read(size) || size == 0) {
        error_ = "the file cannot be read";
        return false;
    }
    at_ = 0;
    filled_ = size;
    return true;
}

bool SaveStateDisk::Reader::Open(const std::filesystem::path& path) {
    if (!file_->Open(path, false)) {
        error_ = "the file cannot be opened";
        return false;
    }
    StateHeader header{};
    error_ = "it is no save state, or it was not finished";
    size_t first = 0;
    if (!file_->Read(first) || first < kStateHeaderSize) return false;
    std::memcpy(&header, file_->piece, sizeof header);
    if (std::memcmp(header.magic, kStateMagic, sizeof header.magic) != 0) return false;
    if (header.version != kStateVersion) {
        otherBuild_ = true;
        error_ = header.version < kStateVersion ? "an older version of the game made it" : "a newer version of the game made it";
        return false;
    }
    error_ = "the file is damaged";
    size_ = header.size;
    sum_ = header.sum;
    aboutSize_ = header.aboutSize;
    if (aboutSize_ < sizeof about_.build || aboutSize_ > size_ || aboutSize_ > (uint64_t(16) << 20) || !Start()) return false;
    std::vector<uint8_t> bytes(static_cast<size_t>(aboutSize_));
    if (!Bytes(bytes.data(), bytes.size())) return false;
    // Before the rest is read: what a file has in it may be different in every build.
    std::memcpy(&about_.build, bytes.data(), sizeof about_.build);
    if (about_.build != ThisBuild() || about_.build == 0) {
        otherBuild_ = true;
        error_ = "another build of the game made it";
        return false;
    }
    SaveState::Detail::In in{bytes.data(), bytes.size()};
    SaveState::Detail::Read(in, about_);
    if (!in.good || in.left != 0) return false;
    error_.clear();
    return true;
}

bool SaveStateDisk::Reader::Check() {
    if (!Start()) return false;
    uint64_t sum = 0, left = size_;
    while (left != 0) {
        if (!Fill()) return false;
        const uint64_t now = std::min<uint64_t>(left, filled_);
        const size_t whole = StateWhole(size_t(now));
        if (whole > filled_ || (now < left && filled_ != kStatePiece)) break;
        sum = StateSum(sum, file_->piece, whole);
        left -= now;
    }
    if (left != 0 || sum != sum_) {
        error_ = "the file is damaged";
        return false;
    }
    if (!Start()) return false;
    std::vector<uint8_t> about(static_cast<size_t>(aboutSize_));
    return Bytes(about.data(), about.size());
}

bool SaveStateDisk::Reader::Bytes(void* to, size_t size) {
    auto* bytes = static_cast<uint8_t*>(to);
    if (size > size_ - read_) {
        error_ = "the file is damaged";
        return false;
    }
    while (size != 0) {
        if (at_ == filled_ && !Fill()) return false;
        const size_t now = std::min(size, filled_ - at_);
        std::memcpy(bytes, file_->piece + at_, now);
        at_ += now;
        read_ += now;
        bytes += now;
        size -= now;
    }
    return true;
}

bool SaveStateDisk::Reader::Block(std::vector<uint8_t>& bytes) {
    uint64_t size = 0;
    if (!Bytes(&size, sizeof size)) return false;
    if (size > size_ - read_) {
        error_ = "the file is damaged";
        return false;
    }
    bytes.resize(size_t(size));
    return Bytes(bytes.data(), bytes.size());
}

// --- The folder

std::vector<std::filesystem::path> SaveStateDisk::Files(const std::filesystem::path& folder, std::string& why) {
    std::vector<std::pair<int64_t, std::filesystem::path>> files;
    bool otherBuild = false;
    std::string unusable;
    std::error_code error;
    for (std::filesystem::directory_iterator file(folder, error), end; !error && file != end; file.increment(error)) {
        const std::filesystem::path& path = file->path();
        // One with ".part" at the end is complete if the game ended just before it got its name.
        if (path.extension() != kStateEnding && !(path.extension() == ".part" && path.stem().extension() == kStateEnding)) continue;
        Reader reader;
        if (reader.Open(path)) files.emplace_back(reader.Of().time, path);
        else if (reader.OtherBuild()) otherBuild = true;
        else unusable = reader.Error() + " (" + RuntimeConfigFile::PathToUtf8(path.filename()) + ")";
    }
    if (files.empty()) {
        why = otherBuild ? "The saved races were made by another version of the game. Only the version that saved a race can go on with it."
              : !unusable.empty() ? "The saved race cannot be used: " + unusable + "."
                         : "There is no saved race in " + RuntimeConfigFile::PathToUtf8(folder) + ".";
    }
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<std::filesystem::path> paths;
    for (auto& [time, path] : files) paths.push_back(std::move(path));
    return paths;
}

void SaveStateDisk::RemoveAutomatic(const std::filesystem::path& folder, const std::string& race) {
    std::error_code ignored;
    for (const char* const more : {"", kStateBefore}) std::filesystem::remove(StatePath(folder, race, true, more), ignored);
    std::filesystem::path part = StatePath(folder, race, true, "");  // the game ended while it was written
    part += ".part";
    std::filesystem::remove(part, ignored);
}
