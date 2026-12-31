#pragma once

// mkw100: a save state in a file (save_state.cpp has the rest). A race of thousands of racers takes hours, and a crash must not end it.
//
// To go on, the game is started with the options the race was started with, by itself (--continue-race). It sets the race up as it did the
// first time, which also draws the pictures that are made once and only the graphics card has. At the race's first step the file is put over
// it: the guest's memory, the variables that are named for save states, and the guest's threads, whose stacks are moved to where they are
// now (host_context.h). All of that holds for one build of the game only.
//
// The file goes straight to the disk, without a copy in memory: a race of 10,240 leaves little of it free. It is written under another name
// and gets its own once it is complete, and the one before it stays, so there is always a good one.

#include "race_recorder.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace SaveStateDisk {

// What the file is of. In front, so that a list of files does not have to read them whole.
struct About {
    uint64_t build = 0;                  // ThisBuild(); stays the first one, so that other builds can tell
    uint64_t system = 0;                 // Windows' own files, whose addresses the stacks have: another number after an update
    int64_t time = 0;                    // seconds since 1970
    std::string race;                    // when it began and what it is: the file's name
    bool automatic = false;              // with " auto" behind it, so that it never replaces one the player made
    uint32_t frame = 0, course = 0, racers = 0;
    std::vector<std::string> arguments;  // that start the race
    RaceRecorder::Kept video;
    template <class See> void SaveStateFields(See&& see) { see(build, system, time, race, automatic, frame, course, racers, arguments, video); }
};

// The program file's content, as a number; 0 if it could not be read, which fits nothing.
uint64_t ThisBuild();

// Both hand on 4 MB at a time and need no more memory than that.
class Writer {
public:
    Writer();
    ~Writer();  // a file that was not finished is deleted
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;

    // `size`: about how much there will be, for the room on the drive.
    bool Open(const std::filesystem::path& folder, const About& about, uint64_t size);
    void Bytes(const void* from, size_t size);      // a failure is remembered until Finish
    void Block(const std::vector<uint8_t>& bytes);  // with its length
    bool Finish();
    const std::string& Error() const { return error_; }
    const std::filesystem::path& Path() const { return path_; }
    uint64_t Size() const { return size_; }

private:
    struct File;
    void Flush();
    void Fail(const char* what);

    std::unique_ptr<File> file_;
    std::filesystem::path path_, part_, before_;
    std::string error_;
    uint64_t size_ = 0, sum_ = 0, aboutSize_ = 0;
    size_t filled_ = 0;
};

class Reader {
public:
    Reader();
    ~Reader();
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;

    // Reads what the file is of. False, and Error says why: it is none, it was not finished, or another build made it.
    bool Open(const std::filesystem::path& path);
    bool OtherBuild() const { return otherBuild_; }
    const About& Of() const { return about_; }
    // Reads all of it once: whether it is as it was written. Then it is where Open left it.
    bool Check();
    bool Bytes(void* to, size_t size);
    bool Block(std::vector<uint8_t>& bytes);
    const std::string& Error() const { return error_; }

private:
    struct File;
    bool Start();
    bool Fill();

    std::unique_ptr<File> file_;
    About about_;
    std::string error_;
    bool otherBuild_ = false;
    uint64_t size_ = 0, sum_ = 0, aboutSize_ = 0, read_ = 0;
    size_t at_ = 0, filled_ = 0;
};

// The complete files of this build, the newest first. `why`: what there is instead if there are none.
std::vector<std::filesystem::path> Files(const std::filesystem::path& folder, std::string& why);
// The automatic saves of a race that is over.
void RemoveAutomatic(const std::filesystem::path& folder, const std::string& race);

} // namespace SaveStateDisk
