#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

// mkw100: the video file of a recorded race (race_recorder.cpp): MP4 with H.264 pictures and AAC sound, made with the
// video functions that come with Windows (Media Foundation), on the graphics card where it can. Nothing has to be
// installed and nothing is shipped for it. On other systems there is none: Available() is false.
//
// While it is written the file is a fragmented MP4, which is complete up to its last seconds if the game ends without
// Close(). Close() turns it into an ordinary one, which every program can jump around in.
//
// All calls for one file come from one thread. Times are in units of 100 ns from the start of the video.
class RaceVideoFile {
public:
    static constexpr uint32_t kSoundRate = 48000;

    static bool Available();

    RaceVideoFile();
    ~RaceVideoFile();
    RaceVideoFile(const RaceVideoFile&) = delete;
    RaceVideoFile& operator=(const RaceVideoFile&) = delete;

    // Both sides even. high: about four times the data, for videos that are cut and encoded again.
    bool Open(const std::filesystem::path& path, uint32_t width, uint32_t height, bool high = false);
    // NV12, BT.709 with the video range: height rows of luma, then height / 2 rows of chroma pairs. Waits while the
    // encoder is behind.
    bool Picture(const uint8_t* nv12, uint32_t stride, int64_t time, int64_t duration);
    // `count` pairs of a left and a right sample at kSoundRate.
    bool Sound(const int16_t* samples, uint32_t count, int64_t time);
    bool Close();

    // Several files of one video in a new one, without encoding anything again. Each piece says when its pictures and its sound begin in the
    // whole; what a file has after the beginning of the next one is left out. All have to be of the same size and from the same encoder.
    struct Piece {
        std::filesystem::path path;
        int64_t pictures = 0, sound = 0;
    };
    static bool Join(const std::vector<Piece>& pieces, const std::filesystem::path& whole, std::string& error);

    // What went wrong in the call that returned false, and how the pictures are encoded.
    const std::string& Error() const;
    const std::string& Encoder() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};
