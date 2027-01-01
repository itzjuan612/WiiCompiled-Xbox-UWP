// Before any header: some of the names below are only declared for Windows 8 and later.
#if defined(_WIN32) && !defined(_WIN32_WINNT)
#define _WIN32_WINNT 0x0A00
#define WINVER 0x0A00
#endif

#include "race_video_file.h"

#if defined(_WIN32)
#include <winapifamily.h>
#endif
// Media Foundation sink-writer capture uses desktop Win32 file helpers; UWP
// builds keep the existing unavailable stub.
#if defined(_WIN32) && WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
// Makes the headers below define their GUIDs right here, so no import library is needed. This file is kept out of
// the unity build for it (runtime/CMakeLists.txt).
#include <initguid.h>
#include <windows.h>
#include <codecapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

template <typename T>
class ComRef {
public:
    ComRef() = default;
    ~ComRef() { Reset(); }
    ComRef(const ComRef&) = delete;
    ComRef& operator=(const ComRef&) = delete;
    T** Put() {
        Reset();
        return &pointer_;
    }
    T* Get() const { return pointer_; }
    T* operator->() const { return pointer_; }
    explicit operator bool() const { return pointer_ != nullptr; }
    void Reset() {
        if (T* old = std::exchange(pointer_, nullptr)) old->Release();
    }

private:
    T* pointer_ = nullptr;
};

// Looked up at run time: Windows without the media features (the "N" editions) still starts the game.
struct MediaFunctions {
    decltype(&::MFStartup) startup = nullptr;
    decltype(&::MFShutdown) shutdown = nullptr;
    decltype(&::MFCreateAttributes) createAttributes = nullptr;
    decltype(&::MFCreateMediaType) createMediaType = nullptr;
    decltype(&::MFCreateMemoryBuffer) createMemoryBuffer = nullptr;
    decltype(&::MFCreateSample) createSample = nullptr;
    decltype(&::MFCreateSinkWriterFromURL) createSinkWriter = nullptr;
    decltype(&::MFCreateSourceReaderFromURL) createSourceReader = nullptr;
    bool found = false;
};

const MediaFunctions& Media() {
    static const MediaFunctions functions = [] {
        MediaFunctions f;
        const HMODULE platform = ::LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        const HMODULE readWrite = ::LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!platform || !readWrite) return f;
        bool all = true;
        const auto find = [&all](HMODULE module, const char* name, auto& function) {
            function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(
                reinterpret_cast<void*>(::GetProcAddress(module, name)));
            all = all && function != nullptr;
        };
        find(platform, "MFStartup", f.startup);
        find(platform, "MFShutdown", f.shutdown);
        find(platform, "MFCreateAttributes", f.createAttributes);
        find(platform, "MFCreateMediaType", f.createMediaType);
        find(platform, "MFCreateMemoryBuffer", f.createMemoryBuffer);
        find(platform, "MFCreateSample", f.createSample);
        find(readWrite, "MFCreateSinkWriterFromURL", f.createSinkWriter);
        find(readWrite, "MFCreateSourceReaderFromURL", f.createSourceReader);
        f.found = all;
        return f;
    }();
    return functions;
}

// The names in codecapi.h need Microsoft's __uuidof; the values are the same.
constexpr GUID kGopSize = {0x95f31b26, 0x95a4, 0x41aa, {0x93, 0x03, 0x24, 0x6a, 0x7f, 0xc6, 0xee, 0xf1}};
constexpr GUID kRateControl = {0x1c0608e9, 0x370c, 0x4710, {0x8a, 0x58, 0xcb, 0x61, 0x81, 0xc4, 0x24, 0x23}};
constexpr GUID kPicturesBetween = {0x8d390aac, 0xdc5c, 0x4200, {0xb5, 0x7f, 0x81, 0x4d, 0x04, 0xba, 0xba, 0xb2}};

constexpr uint32_t kFrameRate = 60;           // the most there can be; the times of the pictures say the rest
constexpr uint32_t kKeyPictures = 120;        // a picture to jump to at least every 120
constexpr uint32_t kSoundBytesPerSecond = 24000;  // 192 kbit/s, the most the encoder takes for two channels
constexpr int64_t kSecond = 10'000'000;
constexpr wchar_t kUnfinished[] = L".part";   // what an ordinary file is called until it is complete

// Whether an encoded picture stands on its own, so that a player can jump to it. The first part with picture data says it.
bool IsKeyPicture(IMFSample* sample) {
    ComRef<IMFMediaBuffer> buffer;
    BYTE* data = nullptr;
    DWORD size = 0;
    if (FAILED(sample->ConvertToContiguousBuffer(buffer.Put())) || FAILED(buffer->Lock(&data, nullptr, &size))) return false;
    int part = 0;
    for (DWORD i = 0; i + 3 < size && part != 1 && part != 5; ++i) {
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) part = data[i + 3] & 31;
    }
    buffer->Unlock();
    return part == 5;
}

// Shared by those that complete a file. Between its last byte and its name nobody has it open: a race that began just then took it for
// a leftover and deleted it, and that video stayed as it was written.
std::shared_mutex g_completing;

// Ordinary files that the game could not finish before it ended; what they were made from is still there. Windows would
// delete one that is just being written as well, so each is opened for nobody else first, which that one refuses.
void RemoveUnfinished(const std::filesystem::path& folder) {
    const std::unique_lock none(g_completing, std::try_to_lock);
    if (!none) return;  // the video of the race before: next time
    std::error_code error;
    for (std::filesystem::directory_iterator file(folder, error), end; !error && file != end; file.increment(error)) {
        const auto& path = file->path();
        if (path.extension() != kUnfinished || path.stem().extension() != L".mp4") continue;
        const HANDLE handle = ::CreateFileW(path.c_str(), DELETE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (handle != INVALID_HANDLE_VALUE) ::CloseHandle(handle);
    }
}

// Set once the graphics card's encoder failed during a video: the rest of the session encodes on the processor.
std::atomic<bool> g_processorOnly{false};

} // namespace

struct RaceVideoFile::State {
    std::filesystem::path path;
    std::string error;
    std::string encoder;
    ComRef<IMFSinkWriter> writer;
    DWORD pictureStream = 0;
    DWORD soundStream = 0;
    bool high = false;
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t waiting = 16;  // pictures given to the encoder and not encoded yet, at most
    bool started = false;   // Media Foundation, on this thread
    bool hardware = false;

    bool Fail(const char* what, HRESULT result) {
        char text[160];
        std::snprintf(text, sizeof text, "%s failed (0x%08lX)", what, static_cast<unsigned long>(result));
        error = text;
        return false;
    }

    bool Start() {
        if (started) return true;
        const HRESULT com = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(com)) return Fail("CoInitializeEx", com);
        if (const HRESULT result = Media().startup(MF_VERSION, MFSTARTUP_LITE); FAILED(result)) {
            ::CoUninitialize();
            return Fail("MFStartup", result);
        }
        started = true;
        return true;
    }

    void Stop() {
        writer.Reset();
        if (!std::exchange(started, false)) return;
        Media().shutdown();
        ::CoUninitialize();
    }

    static void SetColours(IMFMediaType* type) {
        type->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
        type->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
        type->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
        type->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    }

    bool Create(bool onCard);
    std::string EncoderName() const;
    bool AddPictures();
    bool AddSound();
    bool Write(DWORD stream, const void* data, uint32_t stride, uint32_t rowBytes, uint32_t rows, int64_t time,
               int64_t duration);
    bool WaitForEncoder();
    bool Copy(const std::vector<Piece>& pieces, const std::filesystem::path& to);
    bool CopyTo(const std::vector<Piece>& pieces, const std::filesystem::path& to);
};

bool RaceVideoFile::State::Create(bool onCard) {
    hardware = onCard;
    waiting = onCard ? 16 : 32;  // the processor's encoder looks further ahead
    writer.Reset();
    ComRef<IMFAttributes> options;
    if (const HRESULT r = Media().createAttributes(options.Put(), 3); FAILED(r)) return Fail("MFCreateAttributes", r);
    options->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, onCard ? TRUE : FALSE);
    // Pictures and sound come from one thread, so a writer that waits for the other one would never go on.
    // WaitForEncoder does the waiting.
    options->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
    options->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_FMPEG4);
    if (const HRESULT r = Media().createSinkWriter(path.c_str(), nullptr, options.Get(), writer.Put()); FAILED(r)) {
        return Fail("creating the file", r);
    }
    if (!AddPictures() || !AddSound()) return false;
    if (const HRESULT r = writer->BeginWriting(); FAILED(r)) return Fail("starting the encoder", r);
    return true;
}

// Of the encoder the writer chose for the pictures.
std::string RaceVideoFile::State::EncoderName() const {
    ComRef<IMFSinkWriterEx> extended;
    if (FAILED(writer->QueryInterface(__uuidof(IMFSinkWriterEx), reinterpret_cast<void**>(extended.Put())))) return "unknown";
    for (DWORD i = 0;; ++i) {
        GUID category{};
        ComRef<IMFTransform> transform;
        if (FAILED(extended->GetTransformForStream(pictureStream, i, &category, transform.Put()))) return "unknown";
        if (category != MFT_CATEGORY_VIDEO_ENCODER) continue;
        ComRef<IMFAttributes> attributes;
        std::array<wchar_t, 128> name{};
        std::array<char, 256> text{};
        UINT32 length = 0;
        const bool described = SUCCEEDED(transform->GetAttributes(attributes.Put()));
        if (described && SUCCEEDED(attributes->GetString(MFT_FRIENDLY_NAME_Attribute, name.data(), UINT32(name.size()), &length))) {
            ::WideCharToMultiByte(CP_UTF8, 0, name.data(), -1, text.data(), int(text.size()), nullptr, nullptr);
        }
        const bool onCard = described && SUCCEEDED(attributes->GetStringLength(MFT_ENUM_HARDWARE_URL_Attribute, &length));
        return std::string(onCard ? "graphics card" : "processor") + (text[0] != 0 ? std::string(", ") + text.data() : "");
    }
}

bool RaceVideoFile::State::AddPictures() {
    // At 1920x1080 just under 100 MB a minute, `high` 375 MB. The encoder shares it out over kFrameRate pictures a second, so a
    // race with 30 drawn gets half of it.
    const uint32_t bitRate = high ? std::clamp<uint32_t>(width * height * 24, 12'000'000, 60'000'000) : std::clamp<uint32_t>(width * height * 6, 3'000'000, 20'000'000);
    ComRef<IMFMediaType> out;
    if (const HRESULT r = Media().createMediaType(out.Put()); FAILED(r)) return Fail("MFCreateMediaType", r);
    out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    out->SetUINT32(MF_MT_AVG_BITRATE, bitRate);
    out->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    out->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
    ::MFSetAttributeSize(out.Get(), MF_MT_FRAME_SIZE, width, height);
    ::MFSetAttributeRatio(out.Get(), MF_MT_FRAME_RATE, kFrameRate, 1);
    ::MFSetAttributeRatio(out.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    SetColours(out.Get());
    if (const HRESULT r = writer->AddStream(out.Get(), &pictureStream); FAILED(r)) return Fail("adding the pictures", r);

    ComRef<IMFMediaType> in;
    if (const HRESULT r = Media().createMediaType(in.Put()); FAILED(r)) return Fail("MFCreateMediaType", r);
    in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    in->SetUINT32(MF_MT_DEFAULT_STRIDE, width);
    in->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
    ::MFSetAttributeSize(in.Get(), MF_MT_FRAME_SIZE, width, height);
    ::MFSetAttributeRatio(in.Get(), MF_MT_FRAME_RATE, kFrameRate, 1);
    ::MFSetAttributeRatio(in.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    SetColours(in.Get());
    ComRef<IMFAttributes> encoding;
    if (const HRESULT r = Media().createAttributes(encoding.Put(), 3); FAILED(r)) return Fail("MFCreateAttributes", r);
    encoding->SetUINT32(kGopSize, kKeyPictures);
    encoding->SetUINT32(kPicturesBetween, 0);  // no B pictures: they would shift all pictures against the sound
    encoding->SetUINT32(kRateControl, eAVEncCommonRateControlMode_UnconstrainedVBR);
    HRESULT r = writer->SetInputMediaType(pictureStream, in.Get(), encoding.Get());
    if (FAILED(r)) r = writer->SetInputMediaType(pictureStream, in.Get(), nullptr);  // an encoder without these settings
    if (FAILED(r)) return Fail("setting up the picture encoder", r);
    return true;
}

bool RaceVideoFile::State::AddSound() {
    ComRef<IMFMediaType> out;
    if (const HRESULT r = Media().createMediaType(out.Put()); FAILED(r)) return Fail("MFCreateMediaType", r);
    out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    out->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    out->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    out->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kSoundRate);
    out->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    out->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kSoundBytesPerSecond);
    if (const HRESULT r = writer->AddStream(out.Get(), &soundStream); FAILED(r)) return Fail("adding the sound", r);

    ComRef<IMFMediaType> in;
    if (const HRESULT r = Media().createMediaType(in.Put()); FAILED(r)) return Fail("MFCreateMediaType", r);
    in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    in->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    in->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    in->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kSoundRate);
    in->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    in->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
    in->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kSoundRate * 4);
    in->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
    if (const HRESULT r = writer->SetInputMediaType(soundStream, in.Get(), nullptr); FAILED(r)) {
        return Fail("setting up the sound encoder", r);
    }
    return true;
}

bool RaceVideoFile::State::Write(DWORD stream, const void* data, uint32_t stride, uint32_t rowBytes, uint32_t rows,
                                 int64_t time, int64_t duration) {
    const uint32_t bytes = rowBytes * rows;
    ComRef<IMFMediaBuffer> buffer;
    if (const HRESULT r = Media().createMemoryBuffer(bytes, buffer.Put()); FAILED(r)) return Fail("MFCreateMemoryBuffer", r);
    BYTE* target = nullptr;
    if (const HRESULT r = buffer->Lock(&target, nullptr, nullptr); FAILED(r)) return Fail("locking a buffer", r);
    const auto* source = static_cast<const uint8_t*>(data);
    if (stride == rowBytes) {
        std::memcpy(target, source, bytes);
    } else {
        for (uint32_t row = 0; row < rows; ++row) std::memcpy(target + size_t(row) * rowBytes, source + size_t(row) * stride, rowBytes);
    }
    buffer->Unlock();
    buffer->SetCurrentLength(bytes);
    ComRef<IMFSample> sample;
    if (const HRESULT r = Media().createSample(sample.Put()); FAILED(r)) return Fail("MFCreateSample", r);
    sample->AddBuffer(buffer.Get());
    sample->SetSampleTime(time);
    sample->SetSampleDuration(duration);
    if (const HRESULT r = writer->WriteSample(stream, sample.Get()); FAILED(r)) return Fail("encoding", r);
    return true;
}

// The writer takes everything at once and keeps it in memory. An encoder that holds back more pictures than expected
// before the first one comes out gets some more room.
bool RaceVideoFile::State::WaitForEncoder() {
    const auto start = std::chrono::steady_clock::now();
    while (true) {
        MF_SINK_WRITER_STATISTICS statistics{};
        statistics.cb = sizeof statistics;
        if (const HRESULT r = writer->GetStatistics(pictureStream, &statistics); FAILED(r)) return Fail("asking the encoder", r);
        if (statistics.qwNumSamplesReceived - statistics.qwNumSamplesEncoded < waiting) return true;
        const auto waited = std::chrono::steady_clock::now() - start;
        if (waited > std::chrono::seconds(1) && waiting < 64) {
            waiting *= 2;
            return true;
        }
        if (waited > std::chrono::seconds(8)) {
            error = "the video encoder no longer answers";
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

// What the pictures' encoder tells the player in front, such as the size. The same for all of an ordinary file.
static std::vector<UINT8> PictureHeader(IMFMediaType* type) {
    UINT32 size = 0;
    if (FAILED(type->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &size)) || size == 0) return {};
    std::vector<UINT8> header(size);
    if (FAILED(type->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, header.data(), size, &size))) return {};
    return header;
}

// Copies the encoded pictures and sound of the pieces into an ordinary MP4 with the name `to`.
bool RaceVideoFile::State::Copy(const std::vector<Piece>& pieces, const std::filesystem::path& to) {
    ComRef<IMFAttributes> options;
    if (const HRESULT r = Media().createAttributes(options.Put(), 2); FAILED(r)) return Fail("MFCreateAttributes", r);
    options->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
    options->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
    ComRef<IMFSinkWriter> target;
    if (const HRESULT r = Media().createSinkWriter(to.c_str(), nullptr, options.Get(), target.Put()); FAILED(r)) {
        return Fail("creating the ordinary file", r);
    }
    constexpr DWORD kStreams = 2;
    DWORD pictureTarget = 0, soundTarget = 0;
    std::vector<UINT8> header;
    int64_t soundEnd = 0;  // of what is in the new file
    for (size_t piece = 0; piece < pieces.size(); ++piece) {
        ComRef<IMFSourceReader> reader;
        if (const HRESULT r = Media().createSourceReader(pieces[piece].path.c_str(), nullptr, reader.Put()); FAILED(r)) {
            return Fail("reading the file back", r);
        }
        std::array<bool, kStreams> pictures{};
        for (DWORD stream = 0; stream < kStreams; ++stream) {
            ComRef<IMFMediaType> type;
            HRESULT r = reader->GetNativeMediaType(stream, 0, type.Put());
            if (SUCCEEDED(r)) r = reader->SetStreamSelection(stream, TRUE);
            GUID kind{};
            pictures[stream] = SUCCEEDED(r) && SUCCEEDED(type->GetGUID(MF_MT_MAJOR_TYPE, &kind)) && kind == MFMediaType_Video;
            DWORD& number = pictures[stream] ? pictureTarget : soundTarget;
            if (piece == 0) {
                if (SUCCEEDED(r)) r = target->AddStream(type.Get(), &number);
                if (SUCCEEDED(r)) r = target->SetInputMediaType(number, type.Get(), nullptr);
            }
            if (FAILED(r)) return Fail("copying a stream", r);
            if (!pictures[stream]) continue;
            if (piece == 0) {
                header = PictureHeader(type.Get());
            } else if (header.empty() || PictureHeader(type.Get()) != header) {
                error = "the pictures are encoded in another way";
                return false;
            }
        }
        if (piece == 0) {
            if (const HRESULT r = target->BeginWriting(); FAILED(r)) return Fail("starting the copy", r);
        }
        const bool last = piece + 1 == pieces.size();
        const int64_t pictureStart = pieces[piece].pictures, soundStart = std::max(pieces[piece].sound, soundEnd);
        std::array<bool, kStreams> done{};
        while (!(done[0] && done[1])) {
            DWORD stream = 0, flags = 0;
            LONGLONG time = 0;
            ComRef<IMFSample> sample;
            if (const HRESULT r = reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_ANY_STREAM), 0, &stream, &flags, &time, sample.Put());
                FAILED(r)) {
                return Fail("reading the file back", r);
            }
            if (flags & MF_SOURCE_READERF_ERROR) return Fail("reading the file back", E_FAIL);
            if (stream >= kStreams) continue;
            if (sample && !done[stream]) {
                time += pictures[stream] ? pictureStart : soundStart;
                const int64_t end = last ? INT64_MAX : pictures[stream] ? pieces[piece + 1].pictures : pieces[piece + 1].sound;
                LONGLONG duration = 0;
                sample->GetSampleDuration(&duration);
                if (time >= end) {
                    done[stream] = true;  // the next file has it
                    reader->SetStreamSelection(stream, FALSE);
                } else {
                    sample->SetSampleTime(time);
                    if (pictures[stream]) {
                        if (duration > end - time) sample->SetSampleDuration(end - time);
                        // The fragmented file marks the first picture of every fragment as one to jump to, also where it is none.
                        sample->SetUINT32(MFSampleExtension_CleanPoint, IsKeyPicture(sample.Get()) ? TRUE : FALSE);
                    } else {
                        soundEnd = time + duration;
                    }
                    const DWORD number = pictures[stream] ? pictureTarget : soundTarget;
                    if (const HRESULT r = target->WriteSample(number, sample.Get()); FAILED(r)) return Fail("copying", r);
                    MF_SINK_WRITER_STATISTICS statistics{};
                    statistics.cb = sizeof statistics;
                    for (int waited = 0; waited < 2000; ++waited) {  // a slow drive: do not read the whole file into memory
                        if (FAILED(target->GetStatistics(number, &statistics)) || statistics.dwByteCountQueued < (32u << 20)) break;
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                }
            }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) done[stream] = true;
        }
    }
    if (const HRESULT r = target->Finalize(); FAILED(r)) return Fail("finishing the ordinary file", r);
    return true;
}

// The pieces under the name `to`, which is only there once it is complete.
bool RaceVideoFile::State::CopyTo(const std::vector<Piece>& pieces, const std::filesystem::path& to) {
    const std::shared_lock completing(g_completing);
    std::filesystem::path plain = to;
    plain += kUnfinished;
    const bool copied = Copy(pieces, plain);
    if (copied) {
        // A player or a virus scanner may have the recorded file open just now.
        DWORD problem = 0;
        for (int tries = 0; tries < 20; ++tries) {
            if (::MoveFileExW(plain.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
            problem = ::GetLastError();
            if (problem != ERROR_SHARING_VIOLATION && problem != ERROR_ACCESS_DENIED) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
        Fail("replacing the file", HRESULT_FROM_WIN32(problem));
    }
    std::error_code ignored;
    std::filesystem::remove(plain, ignored);
    return false;
}

bool RaceVideoFile::Join(const std::vector<Piece>& pieces, const std::filesystem::path& whole, std::string& error) {
    State state;
    if (!Available()) state.error = "Windows' media features are missing";
    const bool good = Available() && state.Start() && state.CopyTo(pieces, whole);
    state.Stop();
    error = state.error;
    return good;
}

bool RaceVideoFile::Available() { return Media().found; }

RaceVideoFile::RaceVideoFile() : state_(std::make_unique<State>()) {}

RaceVideoFile::~RaceVideoFile() { state_->Stop(); }

bool RaceVideoFile::Open(const std::filesystem::path& path, uint32_t width, uint32_t height, bool high) {
    State& s = *state_;
    if (!Available()) {
        s.error = "Windows' media features are missing";
        return false;
    }
    if (!s.Start()) return false;
    RemoveUnfinished(path.parent_path());
    s.path = path;
    s.width = width;
    s.height = height;
    s.high = high;
    for (const bool onCard : {true, false}) {
        if (onCard && g_processorOnly) continue;
        if (s.Create(onCard)) {
            s.encoder = s.EncoderName();
            return true;
        }
    }
    s.writer.Reset();
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return false;
}

bool RaceVideoFile::Picture(const uint8_t* nv12, uint32_t stride, int64_t time, int64_t duration) {
    State& s = *state_;
    if (!s.writer) return false;
    if (s.WaitForEncoder() && s.Write(s.pictureStream, nv12, stride, s.width, s.height + s.height / 2, time, duration)) return true;
    if (s.hardware) g_processorOnly = true;
    return false;
}

bool RaceVideoFile::Sound(const int16_t* samples, uint32_t count, int64_t time) {
    State& s = *state_;
    if (!s.writer) return false;
    return s.Write(s.soundStream, samples, count * 4, count * 4, 1, time, int64_t(count) * kSecond / kSoundRate);
}

// The file stays as it was written when the ordinary one cannot be made.
bool RaceVideoFile::Close() {
    State& s = *state_;
    if (!s.writer) return false;
    const HRESULT finished = s.writer->Finalize();
    s.writer.Reset();
    const bool good = SUCCEEDED(finished) ? s.CopyTo(std::vector<Piece>{Piece{s.path}}, s.path) : s.Fail("finishing the file", finished);
    s.Stop();
    return good;
}

const std::string& RaceVideoFile::Error() const { return state_->error; }
const std::string& RaceVideoFile::Encoder() const { return state_->encoder; }

#else

struct RaceVideoFile::State {
    std::string error = "race recording needs Windows";
    std::string encoder;
};

bool RaceVideoFile::Available() { return false; }
RaceVideoFile::RaceVideoFile() : state_(std::make_unique<State>()) {}
RaceVideoFile::~RaceVideoFile() = default;
bool RaceVideoFile::Open(const std::filesystem::path&, uint32_t, uint32_t, bool) { return false; }
bool RaceVideoFile::Picture(const uint8_t*, uint32_t, int64_t, int64_t) { return false; }
bool RaceVideoFile::Sound(const int16_t*, uint32_t, int64_t) { return false; }
bool RaceVideoFile::Close() { return false; }
bool RaceVideoFile::Join(const std::vector<Piece>&, const std::filesystem::path&, std::string&) { return false; }
const std::string& RaceVideoFile::Error() const { return state_->error; }
const std::string& RaceVideoFile::Encoder() const { return state_->encoder; }

#endif
