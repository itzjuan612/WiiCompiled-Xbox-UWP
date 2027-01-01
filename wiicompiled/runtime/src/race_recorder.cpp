// mkw100: see race_recorder.h. The pictures come from the drawing library (aurora_begin_capture in aurora/gfx.h), the
// sound from the game's own finished blocks (hle/audio/audio.cpp). A thread of its own puts both into the file
// (race_video_file.cpp).
//
// The game makes its sound by the clock, 32000 samples a second, also when the race runs slower than that. While a
// race is recorded it is made for the race instead: at full speed that is the clock, slower races get 1/60 s of sound
// a step. A race that stands still (the pause menu) gets it by the clock again, for the menu, and none of it goes
// into the video.

#include "race_recorder.h"

#include "audio_backend.h"
#include "course_names.h"
#include "guest_abi/wide_bytes.h"
#include "hle/netplay.h"
#include "local_vs.h"
#include "hle_stubs.h"
#include "memory.h"
#include "race_video_file.h"
#include "runtime_config.h"
#include "runtime_log.h"
#include "save_state.h"
#include "runtime_product.h"

#include "aurora_extras.h"
#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_video.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <fstream>
#include <mutex>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace RaceRecorder {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr uint32_t kStepsPerSecond = 60;
constexpr uint32_t kGameSoundRate = 32000;
constexpr uint32_t kMaxWidth = 1920;
constexpr uint32_t kMaxHeight = 1080;
constexpr uint32_t kStepsForResults = 90 * kStepsPerSecond;   // at most, while the results roll up to the winner
constexpr uint32_t kStepsAfterFinish = 10 * kStepsPerSecond;  // the finish and a look at the results
constexpr uint64_t kSpaceToStart = 5ull << 30;
constexpr uint64_t kSpaceToGoOn = 2ull << 30;

constexpr uint32_t kRacedata = 0x809BD728;  // Racedata*, its race scenario at +0x20
constexpr uint32_t kRacers = 0x24;
constexpr uint32_t kCourse = 0xB68;
constexpr uint32_t kCameraMode = 0xB74;     // 0, 1: a race; above: a course's introduction, a ceremony
constexpr uint32_t kInfoFrames = 0x20;      // Raceinfo
constexpr uint32_t kInfoStage = 0x28;
constexpr uint32_t kStageFinished = 4;

// Pictures waiting for the encoder, 3 MB each at 1920x1080. Then the game waits, or online leaves pictures out. Enough
// for the half second that opening the encoder takes.
constexpr size_t kMostWaiting = 48;
constexpr size_t kSpareBuffers = 4;
constexpr auto kEncoderTimeout = 10s;

// ---------------------------------------------------------------------------------------------------------------------
// One video

struct Picture {
    std::vector<uint8_t> data;  // NV12 without gaps
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t step = 0;
};

// The render thread adds pictures, the game thread adds sound and ends it, its own thread writes the file. Never
// freed, but emptied once it is complete: the drawing library may still hand over a picture for it.
struct Video {
    std::filesystem::path path;
    std::filesystem::path list;    // of moments
    std::filesystem::path whole;   // what the parts become if there are several
    std::vector<KeptPart> parts;   // this one is the last
    uint64_t from = 0;             // the race step it begins with
    bool online = false;
    std::mutex mutex;
    std::condition_variable news;  // for the writer
    std::condition_variable room;  // for the render thread
    std::deque<Picture> pictures;
    std::vector<std::vector<uint8_t>> spare;
    std::deque<std::pair<uint64_t, VideoCaption::Text>> captions;  // from that step on
    std::vector<int16_t> sound;    // at kGameSoundRate, left before right
    uint64_t requested = 0;        // pictures asked for
    uint64_t returned = 0;         // and handed over since
    uint64_t length = 0;           // in steps, once ended
    Clock::time_point endedAt;
    bool ended = false;
    double heldBack = 0;           // seconds the render thread waited for the encoder
    uint32_t leftOut = 0;          // pictures that found no place
    std::atomic<bool> givenUp{false};
    std::atomic<bool> complete{false};
    std::atomic<uint64_t> bytes{0};
};

std::mutex g_noticeMutex;
std::string g_notice;
Clock::time_point g_noticeTime;

void Notice(std::string text) {
    RT_LOGF("recorder", "%s\n", text.c_str());
    std::lock_guard lock(g_noticeMutex);
    g_notice = std::move(text);
    g_noticeTime = Clock::now();
}

void GiveUp(Video& video, std::string reason) {
    if (!video.givenUp.exchange(true)) Notice("Recording ended: " + std::move(reason));
    video.room.notify_all();
    video.news.notify_all();
}

int64_t VideoTime(uint64_t steps) { return int64_t(steps * 10'000'000 / kStepsPerSecond); }

uint64_t FreeSpace(const std::filesystem::path& folder) {
    std::error_code error;
    const auto space = std::filesystem::space(folder, error);
    return error ? UINT64_MAX : uint64_t(space.available);
}

// On the render thread, for every picture asked for.
void OnPicture(const AuroraCapturedFrame* frame, void* user) {
    Video& video = *static_cast<Video*>(user);
    std::unique_lock lock(video.mutex);
    bool wanted = frame->data != nullptr && !video.complete;
    if (video.pictures.size() >= kMostWaiting && !video.givenUp && video.online) {
        ++video.leftOut;  // the other players would wait too; the picture before this one stays longer
        wanted = false;
    } else if (video.pictures.size() >= kMostWaiting && !video.givenUp) {
        const auto start = Clock::now();
        const bool room = video.room.wait_for(lock, kEncoderTimeout, [&] { return video.pictures.size() < kMostWaiting || video.givenUp; });
        video.heldBack += std::chrono::duration<double>(Clock::now() - start).count();
        if (!room) GiveUp(video, "the video encoder does not keep up");
    }
    if (wanted && !video.givenUp) {
        Picture picture{.width = frame->width, .height = frame->height, .step = frame->stamp - std::min(frame->stamp, video.from)};
        if (!video.spare.empty()) {
            picture.data = std::move(video.spare.back());
            video.spare.pop_back();
        }
        lock.unlock();
        const size_t rows = frame->height + frame->height / 2;
        picture.data.resize(rows * frame->width);
        for (size_t row = 0; row < rows; ++row) {
            std::memcpy(picture.data.data() + row * frame->width, frame->data + row * frame->stride, frame->width);
        }
        lock.lock();
        video.pictures.push_back(std::move(picture));
    }
    ++video.returned;
    lock.unlock();
    video.news.notify_one();
}

// The writer's part of a video: from the queues above into the file.
class Writer {
public:
    explicit Writer(Video& video) : video_(video) {
        const SDL_AudioSpec from{.format = SDL_AUDIO_S16, .channels = 2, .freq = int(kGameSoundRate)};
        const SDL_AudioSpec to{.format = SDL_AUDIO_S16, .channels = 2, .freq = int(RaceVideoFile::kSoundRate)};
        resampler_ = SDL_CreateAudioStream(&from, &to);
    }
    ~Writer() { SDL_DestroyAudioStream(resampler_); }
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;

    void Run() {
        while (Step()) {
        }
        Close();
        std::lock_guard lock(video_.mutex);
        video_.complete = true;
        video_.pictures = {};
        video_.spare = {};
        video_.sound = {};
    }

private:
    // One picture and the sound that has come up to now. False once all of the video is in.
    bool Step() {
        std::optional<Picture> picture;
        std::vector<int16_t> sound;
        bool last = false;
        bool waiting = false;
        {
            std::unique_lock lock(video_.mutex);
            const auto ready = [&] { return !video_.pictures.empty() || video_.givenUp || (video_.ended && video_.returned == video_.requested); };
            const bool some = video_.news.wait_for(lock, video_.ended ? 5ms : 100ms, ready);
            if (!video_.pictures.empty()) {
                picture = std::move(video_.pictures.front());
                video_.pictures.pop_front();
            }
            sound.swap(video_.sound);
            // The last pictures come back from the graphics card while no more frames may be drawn.
            waiting = video_.ended && !some;
            last = !picture && (video_.givenUp || (video_.ended && (some || Clock::now() - video_.endedAt > 2s)));
        }
        video_.room.notify_one();
        if (waiting) aurora_poll_captures();
        if (!sound.empty()) SDL_PutAudioStreamData(resampler_, sound.data(), int(sound.size() * sizeof(int16_t)));
        if (picture) Add(std::move(*picture));
        AddSound(UINT64_MAX);
        Look();
        return !last;
    }

    // A picture is written once the next one says how long it was there.
    void Add(Picture picture) {
        if (video_.givenUp) return;
        if (!open_) {
            open_ = file_.Open(video_.path, picture.width, picture.height, RuntimeConfigFile::RecordHighQuality());
            if (!open_) {
                GiveUp(video_, file_.Error());
                return;
            }
            RT_LOGF("recorder", "%ux%u, encoder: %s\n", picture.width, picture.height, file_.Encoder().c_str());
            picture.step = 0;  // the video starts with it
        }
        {
            std::lock_guard lock(video_.mutex);
            while (!video_.captions.empty() && video_.captions.front().first <= picture.step) {
                caption_ = std::move(video_.captions.front().second);
                video_.captions.pop_front();
            }
        }
        VideoCaption::Draw(picture.data.data(), picture.width, picture.height, caption_);
        if (current_) {
            if (picture.step <= current_->step) return;
            WriteCurrent(picture.step);
        }
        current_ = std::move(picture);
    }

    void WriteCurrent(uint64_t until) {
        const int64_t start = VideoTime(current_->step);
        if (!failed_ && !file_.Picture(current_->data.data(), current_->width, start, VideoTime(until) - start)) Fail();
        ++pictures_;
        std::lock_guard lock(video_.mutex);
        if (video_.spare.size() < kSpareBuffers) video_.spare.push_back(std::move(current_->data));
    }

    void AddSound(uint64_t limit) {
        const int available = open_ ? SDL_GetAudioStreamAvailable(resampler_) : 0;
        if (available < 4) return;
        std::vector<int16_t> samples(size_t(available) / 2);
        const int got = SDL_GetAudioStreamData(resampler_, samples.data(), available);
        if (got <= 0) return;
        const uint64_t count = std::min<uint64_t>(uint64_t(got) / 4, limit - std::min(limit, sound_));
        if (count == 0) return;
        const int64_t time = int64_t(sound_ * 10'000'000 / RaceVideoFile::kSoundRate);
        if (!failed_ && !file_.Sound(samples.data(), uint32_t(count), time)) Fail();
        sound_ += count;
    }

    // Now and then: how large the file is, and whether there is still room for it.
    void Look() {
        const auto now = Clock::now();
        if (!open_ || now - looked_ < 1s) return;
        looked_ = now;
        std::error_code error;
        if (const auto size = std::filesystem::file_size(video_.path, error); !error) video_.bytes = size;
        if (FreeSpace(video_.path.parent_path()) < kSpaceToGoOn) GiveUp(video_, "less than 2 GB free on the drive");
    }

    void Fail() {
        failed_ = true;
        GiveUp(video_, file_.Error());
    }

    void Close() {
        if (!open_) return;
        const uint64_t shown = current_ ? current_->step + 1 : 0;
        const uint64_t length = video_.givenUp ? shown : std::max(video_.length, shown);
        if (current_) WriteCurrent(length);
        SDL_FlushAudioStream(resampler_);
        AddSound(length * RaceVideoFile::kSoundRate / kStepsPerSecond);
        const auto start = Clock::now();
        const bool good = file_.Close();
        const double took = std::chrono::duration<double>(Clock::now() - start).count();
        double waited = 0;
        uint32_t leftOut = 0;
        {
            std::lock_guard lock(video_.mutex);
            waited = video_.heldBack;
            leftOut = video_.leftOut;
        }
        std::error_code error;
        const auto size = std::filesystem::file_size(video_.path, error);
        if (!error) video_.bytes = size;
        RT_LOGF("recorder", "%s: %.1f s, %u pictures (%u left out), %.1f MB, completed in %.1f s; the game waited %.2f s for the encoder\n",
                RuntimeConfigFile::PathToUtf8(video_.path.filename()).c_str(), double(length) / kStepsPerSecond, pictures_, leftOut,
                double(video_.bytes) / 1e6, took, waited);
        if (!good) Notice("The video could not be completed (" + file_.Error() + "). It stays as it was recorded; some players can't jump in it.");
        if (video_.parts.size() > 1) Join();
    }

    // A race that went on after a restart: all its parts in one file. Only this last part is then deleted, the earlier ones may have
    // more of the race than was used.
    void Join() {
        std::vector<RaceVideoFile::Piece> pieces;
        for (const KeptPart& part : video_.parts) {
            pieces.push_back({RuntimeConfigFile::PathFromUtf8(part.path), VideoTime(part.step), int64_t(part.sound * 10'000'000 / kGameSoundRate)});
        }
        std::string error;
        std::error_code ignored;
        if (FreeSpace(video_.path.parent_path()) < kSpaceToGoOn + SizeOf(pieces)) {
            error = "not enough room on the drive";
        } else if (RaceVideoFile::Join(pieces, video_.whole, error)) {
            std::filesystem::remove(video_.path, ignored);
            Notice("The video of the whole race is complete: " + RuntimeConfigFile::PathToUtf8(video_.whole.filename()));
            return;
        }
        Notice("The parts of the video could not be put together (" + error + "). They follow each other without a gap.");
    }

    static uint64_t SizeOf(const std::vector<RaceVideoFile::Piece>& pieces) {
        uint64_t bytes = 0;
        for (const RaceVideoFile::Piece& piece : pieces) {
            std::error_code error;
            if (const auto size = std::filesystem::file_size(piece.path, error); !error) bytes += size;
        }
        return bytes;
    }

    Video& video_;
    RaceVideoFile file_;
    SDL_AudioStream* resampler_ = nullptr;
    std::optional<Picture> current_;
    VideoCaption::Text caption_;
    uint64_t sound_ = 0;  // samples written, at RaceVideoFile::kSoundRate
    uint32_t pictures_ = 0;
    Clock::time_point looked_;
    bool open_ = false;
    bool failed_ = false;
};

// ---------------------------------------------------------------------------------------------------------------------
// The race (game thread)

std::atomic<bool> g_on{RuntimeConfigFile::RecordRaces() || std::getenv("MKW100_TEST_RECORD") != nullptr};
std::atomic<Video*> g_video{nullptr};  // the race being recorded
std::atomic<uint64_t> g_step{0};       // its steps since the start of the video
std::atomic<bool> g_over{false};       // the game ends
std::mutex g_videosMutex;
std::vector<Video*> g_videos;          // all of them, for Finish

uint32_t g_scene = 0;                  // the Raceinfo of the race, with its last stage and frame
uint32_t g_stage = 0;
uint32_t g_frames = 0;
MKW_SAVE_STATE(g_stage, g_frames);  // a race that was put back is not another one
uint32_t g_stepsFinished = 0;
bool g_held = false;                   // Hold
std::optional<Kept> g_goOn;            // a race that is to go on with its video
bool g_sceneDone = false;              // recorded, or not to be recorded

std::deque<Clock::time_point> g_stepTimes;  // of the last second
double g_stepSeconds = 0;              // what a step takes at the moment
bool g_stepping = false;               // the race goes on, not paused
bool g_stepped = false;                // since the last frame
uint32_t g_framesWithoutStep = 0;
int64_t g_soundMicros = 0;             // sound given out for the video, against g_step
uint64_t g_soundSamples = 0;           // and what came of it
std::atomic<uint32_t> g_soundDropped{0};  // blocks left out and silences put in, both only after a disturbance
std::atomic<uint32_t> g_soundFilled{0};

// How far the sound made may be ahead of the race and behind it. Within, the clock decides.
constexpr int64_t kSoundAhead = 25'000;
constexpr int64_t kSoundBehind = 40'000;

void SetStepping(bool on) {
    if (on == g_stepping) return;
    g_stepping = on;
    g_soundMicros = int64_t(g_soundSamples * 1'000'000 / kGameSoundRate);
    if (!on) AudioBackend::Instance().SetPace(0.0f);
}

// The time until the next step is not one the race took.
void Pause() {
    SetStepping(false);
    g_stepTimes.clear();
}

// How fast the race runs against the clock, over the last second. Its longest step does not count: a single hitch is
// over before the sound could follow it.
void MeasurePace() {
    const auto now = Clock::now();
    g_stepTimes.push_back(now);
    while (g_stepTimes.size() > 3 && now - g_stepTimes.front() > 1s) g_stepTimes.pop_front();
    const size_t steps = g_stepTimes.size() - 1;
    if (steps == 0) return;
    auto time = now - g_stepTimes.front();
    size_t counted = steps;
    if (steps > 2) {
        Clock::duration longest{};
        for (size_t i = 1; i <= steps; ++i) longest = std::max(longest, g_stepTimes[i] - g_stepTimes[i - 1]);
        time -= longest;
        --counted;
    }
    g_stepSeconds = std::max(std::chrono::duration<double>(time).count(), 1e-4) / double(counted);
    AudioBackend::Instance().SetPace(float(1.0 / (g_stepSeconds * kStepsPerSecond)));
}

// Any thread. True if there was one to end.
bool EndVideo() {
    Video* const video = g_video.exchange(nullptr);
    if (video == nullptr) return false;
    if (g_soundDropped != 0 || g_soundFilled != 0) {
        RT_LOGF("recorder", "sound: %u blocks left out, %u silences put in\n", g_soundDropped.load(), g_soundFilled.load());
    }
    {
        std::lock_guard lock(video->mutex);
        video->ended = true;
        video->endedAt = Clock::now();
        video->length = g_step + 1 - std::min<uint64_t>(g_step + 1, video->from);
    }
    video->news.notify_all();
    return true;
}

void End() {
    if (EndVideo()) Pause();
}

// "2026-12-23 07-05-12 Luigi Circuit 1024 racers". A mod's courses have names of their own, which only it knows.
std::string NameOf(uint32_t racedata) {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char text[64];
    std::strftime(text, sizeof text, "%Y-%m-%d %H-%M-%S", &local);
    std::string name = text;
    if (!RuntimeProduct::IsRetroRewind()) {
        const uint32_t id = Memory::Read32(racedata + kCourse);
        const auto course = std::find_if(kCourseNames.begin(), kCourseNames.end(), [&](const CourseName& c) { return c.id == id; });
        if (course != kCourseNames.end()) name += std::string(" ") + course->name;
    }
    return name + " " + std::to_string(WideBytes::Read(racedata + kRacers)) + " racers";
}

// The first free name for one more part.
std::filesystem::path PartPath(const std::filesystem::path& first) {
    for (uint32_t number = 2;; ++number) {
        std::filesystem::path path = first.parent_path() / first.stem();
        path += " (part " + std::to_string(number) + ").mp4";
        std::error_code error;
        if (!std::filesystem::exists(path, error)) return path;
    }
}

// The first free name of these: "<name>.mp4", "<name> (2).mp4" and so on. A list of moments keeps its name too, and so does a video that
// is still being completed: its file may not be there yet.
std::filesystem::path FreePath(const std::filesystem::path& folder, const std::string& name) {
    for (uint32_t number = 1;; ++number) {
        const auto path = folder / RuntimeConfigFile::PathFromUtf8(name + (number > 1 ? " (" + std::to_string(number) + ")" : "") + ".mp4");
        std::error_code error;
        if (std::filesystem::exists(path, error) || std::filesystem::exists(std::filesystem::path(path).replace_extension(".txt"), error)) continue;
        std::lock_guard lock(g_videosMutex);
        if (std::none_of(g_videos.begin(), g_videos.end(), [&](const Video* video) { return video->path == path || video->whole == path; })) return path;
    }
}

// Null: from the race's first step.
bool Start(uint32_t racedata, const Kept* before = nullptr) {
    const auto folder = Folder();
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    if (error) {
        Notice("No recording: the folder for the videos could not be made (" + error.message() + ")");
        return false;
    }
    if (FreeSpace(folder) < kSpaceToStart) {
        Notice("No recording: less than 5 GB free on the drive");
        return false;
    }
    auto* const video = new Video;
    g_step = 0;
    g_stepsFinished = 0;
    g_soundSamples = 0;
    if (before == nullptr) {
        video->path = FreePath(folder, NameOf(racedata));
        video->list = std::filesystem::path(video->path).replace_extension(".txt");
    } else {
        const auto first = RuntimeConfigFile::PathFromUtf8(before->parts.front().path);
        video->path = PartPath(first);
        // A race can be continued from the same save again: the video of the first time stays.
        video->whole = FreePath(first.parent_path(), RuntimeConfigFile::PathToUtf8(first.stem()) + " (whole race)");
        video->list = std::filesystem::path(video->whole).replace_extension(".txt");
        video->parts = before->parts;
        video->from = before->step + 1;
        g_step = before->step + 1;
        g_stepsFinished = before->finished;
        g_soundSamples = before->sound;
        // The moments up to there; later ones happen again.
        std::ifstream from(RuntimeConfigFile::PathFromUtf8(before->list), std::ios::binary);
        std::string text(from ? size_t(before->listSize) : 0, '\0');
        from.read(text.data(), std::streamsize(text.size()));
        text.resize(size_t(std::max<std::streamsize>(from.gcount(), 0)));
        from.close();
        if (!text.empty()) std::ofstream(video->list, std::ios::binary | std::ios::trunc).write(text.data(), std::streamsize(text.size()));
    }
    video->parts.push_back({RuntimeConfigFile::PathToUtf8(video->path), video->from, g_soundSamples});
    video->online = Netplay::Active();
    RT_LOGF("recorder", "recording %s\n", RuntimeConfigFile::PathToUtf8(video->path).c_str());
    {
        std::lock_guard lock(g_videosMutex);
        g_videos.push_back(video);
    }
    std::thread([video] { Writer(*video).Run(); }).detach();
    aurora_begin_capture(&OnPicture, video, kMaxWidth, kMaxHeight);
    g_stepSeconds = 0;
    g_soundDropped = 0;
    g_soundFilled = 0;
    g_video = video;
    return true;
}

} // namespace

bool Available() { return RaceVideoFile::Available(); }

bool Enabled() { return g_on; }

void RecordThisRun() { g_on = true; }

void SetEnabled(bool on) {
    if (g_on.exchange(on) != on) RuntimeConfigFile::SetRecordRaces(on);
}

std::filesystem::path Folder() { return RuntimeConfigFile::ApplicationDataDirectory() / "Recordings"; }

Status CurrentStatus() {
    Status status;
    if (const Video* const video = g_video) {
        status.recording = true;
        status.seconds = uint32_t(g_step / kStepsPerSecond);
        status.bytes = video->bytes;
    }
    {
        std::lock_guard lock(g_videosMutex);
        for (const Video* const video : g_videos) status.finishing += video != g_video && !video->complete;
    }
    std::lock_guard lock(g_noticeMutex);
    if (!g_notice.empty() && Clock::now() - g_noticeTime < 15s) status.notice = g_notice;
    return status;
}

void RaceStep(uint32_t raceinfo) {
    if (g_over || g_held || (!g_on && g_video == nullptr)) return;
    const uint32_t stage = Memory::Read32(raceinfo + kInfoStage);
    const uint32_t frames = Memory::Read32(raceinfo + kInfoFrames);
    if (raceinfo != g_scene || stage < g_stage || frames < g_frames) {  // another race, or this one from the start
        End();
        g_scene = raceinfo;
        g_sceneDone = false;
        g_goOn.reset();
    }
    g_stage = stage;
    g_frames = frames;
    g_stepped = true;
    g_framesWithoutStep = 0;
    if (!g_on) {  // switched off during the race; on again starts another video
        End();
        return;
    }
    if (const Video* const video = g_video; video != nullptr && video->givenUp) {
        End();
        g_sceneDone = true;
    }
    if (g_sceneDone) return;
    if (g_video == nullptr) {
        // A netplay watcher runs through the part it missed as fast as it can.
        if (VI_HLE_TurboEnabled()) return;
        const uint32_t racedata = Memory::Read32(kRacedata);
        const std::optional<Kept> before = std::exchange(g_goOn, std::nullopt);
        if (!Available() || Memory::Read32(racedata + kCameraMode) > 1 || !Start(racedata, before ? &*before : nullptr)) {
            g_sceneDone = true;
            return;
        }
    } else {
        ++g_step;
    }
    SetStepping(true);
    MeasurePace();
    if (stage >= kStageFinished && ++g_stepsFinished > (LocalVs::ResultsStillScroll() ? kStepsForResults : kStepsAfterFinish)) {
        g_sceneDone = true;
        End();
    }
}

bool Recording() {
    const Video* const video = g_video;
    return video != nullptr && !video->givenUp;
}

// Written line by line: a race that is broken off keeps its list.
void Moment(std::string_view text) {
    const Video* const video = g_video;
    if (video == nullptr || video->givenUp) return;
    const uint64_t seconds = g_step / kStepsPerSecond;
    char time[32];
    if (seconds >= 3600) std::snprintf(time, sizeof time, "%u:%02u:%02u", uint32_t(seconds / 3600), uint32_t(seconds / 60 % 60), uint32_t(seconds % 60));
    else std::snprintf(time, sizeof time, "%u:%02u", uint32_t(seconds / 60), uint32_t(seconds % 60));
    std::ofstream list(video->list, std::ios::app);
    list << time << ' ' << text << '\n';
}

static VideoCaption::View g_captionView;  // the last one asked for
static void WriteCaption(const VideoCaption::Text& text) {
    static VideoCaption::Text last;
    static const Video* of = nullptr;
    Video* const video = g_video;
    if (video == nullptr || (video == of && text == last)) return;
    of = video;
    last = text;
    std::lock_guard lock(video->mutex);
    video->captions.emplace_back(g_step - std::min<uint64_t>(g_step, video->from), text);
}
static VideoCaption::Text g_caption;  // and the rest
MKW_SAVE_STATE(g_captionView, g_caption);  // for a race that goes on from a file: the next part of the video begins with them

void Caption(const VideoCaption::Text& text) {
    g_caption = text;
    g_caption.view = g_captionView;
    WriteCaption(g_caption);
}

void CaptionView(const VideoCaption::View& view) {
    g_captionView = g_caption.view = view;
    WriteCaption(g_caption);
}

void RaceLeft() {
    g_goOn.reset();
    if (!g_on && g_video == nullptr) return;
    g_sceneDone = true;  // it goes on for a few steps while the screen fades
    End();
}

void BeforePresent(bool gamePicture) {
    if (!g_on && g_video == nullptr) return;
    if (!std::exchange(g_stepped, false)) {
        ++g_framesWithoutStep;
        if (g_framesWithoutStep == 3) Pause();
        if (g_framesWithoutStep == 10 && g_sceneDone) g_scene = 0;  // loading: the next step belongs to another race
        return;
    }
    Video* const video = g_video;
    if (!gamePicture || video == nullptr) return;
    {
        std::lock_guard lock(video->mutex);
        ++video->requested;
    }
    aurora_capture_frame(g_step);
}

bool SoundFollowsRace() { return g_video != nullptr && g_stepping; }

int64_t SoundMicros(int64_t real) {
    if (g_video == nullptr || !g_stepping) return real;
    // Something waits, perhaps for sound: go on by the clock. How long a step takes is only known after the second one.
    const double longest = g_stepSeconds > 0.0 ? 1.0 + 10.0 * g_stepSeconds : 15.0;
    if (std::chrono::duration<double>(Clock::now() - g_stepTimes.back()).count() > longest) {
        SetStepping(false);
        return real;
    }
    const int64_t ahead = g_soundMicros - int64_t(g_step * 1'000'000 / kStepsPerSecond);
    const int64_t micros = std::max<int64_t>(std::clamp(real, -kSoundBehind - ahead, kSoundAhead - ahead), 0);
    g_soundMicros += micros;
    return micros;
}

void Sound(uint32_t address, uint32_t bytes) {
    Video* const video = g_video;
    if (video == nullptr || !g_stepping || bytes < 4) return;
    const uint8_t* source = nullptr;
    try {
        source = static_cast<const uint8_t*>(Memory::GetPointer(address, bytes));
    } catch (const Memory::AccessViolation&) {
        return;
    }
    if (source == nullptr) return;
    const uint64_t due = g_step * kGameSoundRate / kStepsPerSecond;
    if (g_soundSamples > due + kGameSoundRate / 10) {
        ++g_soundDropped;
        return;
    }
    const uint32_t count = bytes / 4;
    std::lock_guard lock(video->mutex);
    if (g_soundSamples + kGameSoundRate / 7 < due) {
        ++g_soundFilled;
        video->sound.resize(video->sound.size() + size_t(due - g_soundSamples) * 2);
        g_soundSamples = due;
    }
    for (uint32_t i = 0; i < count; ++i, source += 4) {
        video->sound.push_back(int16_t(source[2] << 8 | source[3]));
        video->sound.push_back(int16_t(source[0] << 8 | source[1]));
    }
    g_soundSamples += count;
}

std::string RaceName(uint32_t racedata) { return NameOf(racedata); }

Kept Keep() {
    Kept kept;
    kept.done = g_sceneDone;
    const Video* const video = g_video;
    if (video == nullptr || video->givenUp) return kept;
    kept.parts = video->parts;
    kept.step = g_step;
    kept.sound = g_soundSamples;
    kept.finished = g_stepsFinished;
    kept.list = RuntimeConfigFile::PathToUtf8(video->list);
    std::error_code error;
    if (const auto size = std::filesystem::file_size(video->list, error); !error) kept.listSize = size;
    return kept;
}

void Hold(bool on) { g_held = on; }

void GoOn(const Kept& kept, uint32_t raceinfo) {
    g_held = false;
    End();
    g_scene = raceinfo;  // its stage and frame are back already
    g_sceneDone = kept.done;
    g_goOn.reset();
    if (kept.parts.empty()) return;
    for (const KeptPart& part : kept.parts) {
        std::error_code error;
        if (std::filesystem::exists(RuntimeConfigFile::PathFromUtf8(part.path), error)) continue;
        Notice("The first part of the video is not there any more. The rest of the race gets a video of its own.");
        return;
    }
    g_goOn = kept;  // with the next step
}

void Finish() {
    // Not always on the game thread, which then goes on until the process ends.
    g_over = true;
    EndVideo();
    const auto unfinished = [] {
        std::lock_guard lock(g_videosMutex);
        return std::any_of(g_videos.begin(), g_videos.end(), [](const Video* video) { return !video->complete; });
    };
    if (!unfinished()) return;
    // The game is over for the player.
    int windows = 0;
    if (SDL_Window** const list = SDL_IsMainThread() ? SDL_GetWindows(&windows) : nullptr) {
        for (int i = 0; i < windows; ++i) SDL_HideWindow(list[i]);
        SDL_free(list);
    }
    for (const auto start = Clock::now(); unfinished() && Clock::now() - start < 60s;) {
        EndVideo();  // one that started at this very moment
        std::this_thread::sleep_for(5ms);
    }
}

} // namespace RaceRecorder
