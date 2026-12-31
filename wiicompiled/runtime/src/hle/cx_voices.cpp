// mkw100: custom characters speak with their own voices (--race-skins=cx:all, --race-own-skin).
//
// Character Expansion keeps voices in Character/Sound: GRP_VO_<CHAR>-<n>_<KIND>.brwsd (a wave sound file with its waves behind it) and
// .brbnk (the bank of the few voices that are sequences), for the same kinds as the disc's groups GRP_VO_<CHAR>_<KIND>: PC, NPC,
// GOL_TOP, ... A file ending in .<character> (".toad") is laid out like that character's voices, and <char>-<n>.silent says nothing.
//
// Retro Rewind loads a voice over a stock character's group, which gives a race 24 at most. Here the game keeps the stock voices and
// starts them as ever; only the data of the one that starts are the racer's own: the clip alone, copied into a pool in the extra RAM
// when it is heard (all of them are 500 MB). The file address is asked for when a sound is prepared and when its note begins:
// SoundArchivePlayer::PrepareWaveSoundImpl / WsdCallback::GetWaveSoundData, and SeqNoteOnCallback::NoteOn for sequences.
// Sound only: nothing in the race reads any of it.

#include "hle/cx_voices.h"

#include "abi_bridge.h"
#include "guest_abi/player_slots.h"
#include "guest_abi/wide_bytes.h"
#include "guest_function_imports.h"
#include "hle/base_skins.h"
#include "kart_workers.h"
#include "memory.h"
#include "runtime_config.h"
#include "runtime_log.h"
#include "save_state.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

namespace cxv_fs = std::filesystem;
using CxvBytes = std::vector<uint8_t>;

constexpr uint32_t kCxvPool = Memory::kExtraRamCachedBase, kCxvPoolSize = 16u * 1024u * 1024u;
constexpr uint32_t kCxvRaceinfo = 0x809BD730;
constexpr uint32_t kCxvLink = 0x6C0;        // CharacterActor: its kart's link
constexpr uint32_t kCxvStillHeard = 600;    // race frames a clip is left alone after it began
constexpr uint32_t kCxvHead = 0x10000;      // of a file: the sounds and the table of its waves are in here
constexpr uint32_t kCxvPlayerInSound = 0x100;  // SeqSound: its SeqPlayer

uint32_t Cxv32(const CxvBytes& b, size_t at) {
    return at + 4 <= b.size() ? uint32_t(b[at]) << 24 | uint32_t(b[at + 1]) << 16 | uint32_t(b[at + 2]) << 8 | b[at + 3] : 0u;
}
void CxvPut32(CxvBytes& b, size_t at, uint32_t v) {
    if (at + 4 > b.size()) return;
    for (int i = 0; i < 4; ++i) b[at + i] = uint8_t(v >> (24 - 8 * i));
}

// What the disc's sound archive (revo_kart.brsar) says about the stock voices.
struct CxvFile { std::string character, kind; };      // "FK", "NPC"
struct CxvArchive {
    std::unordered_map<uint32_t, CxvFile> files;                      // by file id
    std::map<std::pair<uint32_t, uint32_t>, std::string> labels;      // file id, sound in it -> "NPC_ATK2", without VO_FK_
    std::map<std::string, uint32_t> sounds;                           // "FK_NPC_ATK2" -> the sound in its file
};

struct CxvVoice { cxv_fs::path path; std::string like; };             // like: the character it is laid out as, or empty
struct CxvFolder {
    std::map<std::string, CxvVoice> waves, banks;                     // "FK-23_NPC"
    std::set<std::string> silent;                                     // "KP-16"
};

std::string CxvUpper(std::string s) {
    for (char& c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

CxvArchive CxvReadArchive() {
    CxvArchive a;
    const cxv_fs::path root = RuntimeConfigFile::Get().dvdRoot.value_or("");
    CxvBytes b;
    for (const cxv_fs::path& path : {root / "files/sound/revo_kart.brsar", root / "sound/revo_kart.brsar"}) {
        std::ifstream file(path, std::ios::binary);
        if (!file) continue;
        b.resize(0x400000);  // the names and tables are at the front
        file.read(reinterpret_cast<char*>(b.data()), std::streamsize(b.size()));
        b.resize(size_t(file.gcount()));
        break;
    }
    if (Cxv32(b, 0) != 0x52534152) return a;  // RSAR
    const uint32_t symb = Cxv32(b, 0x10) + 8, info = Cxv32(b, 0x18) + 8, strings = symb + Cxv32(b, symb);
    const auto name = [&](uint32_t id) {
        std::string s;
        if (id >= Cxv32(b, strings)) return s;
        for (size_t at = symb + Cxv32(b, strings + 4 + 4 * size_t(id)); at < b.size() && b[at] != 0 && s.size() < 64; ++at) s.push_back(char(b[at]));
        return s;
    };
    const auto table = [&](uint32_t at) {
        std::vector<uint32_t> t;
        const uint32_t count = std::min<uint32_t>(Cxv32(b, at), 0x10000);
        for (uint32_t i = 0; i < count; ++i) t.push_back(info + Cxv32(b, at + 8 + 8 * size_t(i)));
        return t;
    };
    const auto part = [&](uint32_t k) { return table(info + Cxv32(b, info + 8 * k + 4)); };
    for (const uint32_t group : part(4)) {
        const std::string label = name(Cxv32(b, group));  // GRP_VO_FK_GOL_TOP
        const size_t end = label.find('_', 7);
        if (label.rfind("GRP_VO_", 0) != 0 || end == std::string::npos) continue;
        const std::string kind = label.substr(end + 1);
        if (kind != "PC" && kind != "NPC" && kind.rfind("CAN_", 0) != 0 && kind.rfind("GOL_", 0) != 0) continue;
        for (const uint32_t item : table(info + Cxv32(b, group + 0x24))) a.files.emplace(Cxv32(b, item), CxvFile{label.substr(7, end - 7), kind});
    }
    for (const uint32_t sound : part(0)) {
        const auto file = a.files.find(Cxv32(b, sound + 4));
        if (file == a.files.end() || b[std::min<size_t>(sound + 0x16, b.size() - 1)] != 3) continue;  // 3: a wave sound
        const std::string label = name(Cxv32(b, sound)), start = "VO_" + file->second.character + "_";
        if (label.rfind(start, 0) != 0) continue;
        const uint32_t index = Cxv32(b, info + Cxv32(b, sound + 0x1C));
        a.labels[{file->first, index}] = label.substr(start.size());
        a.sounds[label.substr(3)] = index;
    }
    return a;
}

CxvFolder CxvReadFolder() {
    static const std::map<std::string, std::string> kLike{
        {"MARIO", "MR"}, {"LUIGI", "LG"}, {"PEACH", "PC"}, {"DAISY", "DS"}, {"BIRDO", "CA"}, {"BOWSER_JR", "JR"}, {"BABY_MARIO", "BMR"},
        {"BABY_LUIGI", "BLG"}, {"BABY_PEACH", "BPC"}, {"BABY_DAISY", "BDS"}, {"TOADETTE", "KK"}, {"TOAD", "KO"}, {"WARIO", "WR"},
        {"WALUIGI", "WL"}, {"BOWSER", "KP"}, {"DONKEY_KONG", "DK"}, {"FUNKY_KONG", "FK"}, {"YOSHI", "YS"}, {"ROSALINA", "RS"}, {"DIDDY_KONG", "DD"}};
    CxvFolder f;
    std::error_code ec;
    const cxv_fs::path folder = BaseSkins::VoiceFolder();
    if (folder.empty()) return f;
    for (const auto& entry : cxv_fs::directory_iterator(folder, cxv_fs::directory_options::skip_permission_denied, ec)) {
        const std::string name = CxvUpper(entry.path().filename().string());
        const size_t dot = name.find('.');
        if (dot == std::string::npos) continue;
        if (name.substr(dot) == ".SILENT") {
            f.silent.insert(name.substr(0, dot));
            continue;
        }
        if (name.rfind("GRP_VO_", 0) != 0) continue;
        const size_t second = name.find('.', dot + 1);
        const std::string type = name.substr(dot + 1, second == std::string::npos ? std::string::npos : second - dot - 1);
        CxvVoice voice{entry.path(), ""};
        if (second != std::string::npos) {
            const auto like = kLike.find(name.substr(second + 1));
            if (like == kLike.end()) continue;
            voice.like = like->second;
        }
        auto& into = type == "BRBNK" ? f.banks : f.waves;
        if (type != "BRBNK" && type != "BRWSD" && type != "BRSWD") continue;
        const std::string key = name.substr(7, dot - 7);
        if (voice.like.empty()) into[key] = voice; else into.emplace(key, voice);  // its own layout goes first
    }
    return f;
}

const CxvArchive& CxvStock() { static const CxvArchive archive = CxvReadArchive(); return archive; }
const CxvFolder& CxvOwn() { static const CxvFolder folder = CxvReadFolder(); return folder; }

// A folder with few characters needs little of the pool: twice what its files have, so clips that may still be heard never fill it.
uint32_t CxvNeeds() {
    uint64_t bytes = 0;
    std::error_code ec;
    for (const auto* voices : {&CxvOwn().waves, &CxvOwn().banks})
        for (const auto& [key, voice] : *voices) if (const auto size = cxv_fs::file_size(voice.path, ec); !ec) bytes += size;
    return uint32_t(std::clamp<uint64_t>((bytes * 2 + 0xFFFFF) & ~uint64_t(0xFFFFF), 3u << 20, kCxvPoolSize));
}

bool CxvOn() { return CxVoices::PoolSize() != 0; }

// The pool: clips one after the other, round and round. One that may still be heard is stepped over.
struct CxvClip { uint32_t data = 0, waves = 0, size = 0, heard = 0; };
std::mutex g_cxvLock;                                    // karts on several cores start voices, the sound thread reads them
std::map<std::string, CxvClip> g_cxvClips;               // "FK-23_NPC 5"
std::map<uint32_t, std::string> g_cxvAt;                 // address -> clip
std::map<std::string, CxvBytes> g_cxvHeads;              // the first kCxvHead bytes of the files used
std::unordered_map<uint32_t, uint32_t> g_cxvSequences;   // SeqPlayer -> its racer
uint32_t g_cxvNext = 0;
MKW_SAVE_STATE(g_cxvClips, g_cxvAt, g_cxvSequences, g_cxvNext);  // the pool itself is in the guest's memory
std::atomic<uint32_t> g_cxvSpoken{0}, g_cxvMissed{0};

thread_local int t_cxvRacer = -1;                                // the racer whose CharacterActor starts a voice
thread_local uint32_t t_cxvFile = ~0u, t_cxvData = 0, t_cxvWaves = 0;  // what GetFile[WaveData]Address gives for one file
thread_local uint32_t t_cxvAsked = 0;

uint32_t CxvFrame() {
    const uint32_t raceinfo = Memory::Read32(kCxvRaceinfo);
    return Memory::IsObjectRam(raceinfo) ? Memory::Read32(raceinfo + 0x20) : 0;
}

uint32_t CxvPlace(uint32_t size, uint32_t frame) {
    size = (size + 63) & ~31u;
    const uint32_t pool = CxVoices::PoolSize();
    if (size > pool / 4) return 0;
    uint32_t at = g_cxvNext;
    for (int turns = 0; turns < 2;) {
        if (at + size > pool) { at = 0; ++turns; continue; }
        uint32_t past = 0;
        std::vector<uint32_t> old;
        for (const auto& [address, key] : g_cxvAt) {
            const CxvClip& clip = g_cxvClips[key];
            const uint32_t begin = address - kCxvPool;
            if (begin >= at + size || begin + clip.size <= at) continue;
            if (clip.heard <= frame && frame - clip.heard < kCxvStillHeard) past = begin + clip.size; else old.push_back(address);
        }
        if (past != 0) { at = (past + 31) & ~31u; continue; }
        for (const uint32_t address : old) { g_cxvClips.erase(g_cxvAt[address]); g_cxvAt.erase(address); }
        g_cxvNext = at + size;
        return kCxvPool + at;
    }
    return 0;
}

CxvBytes CxvRead(const cxv_fs::path& path, uint64_t from, size_t size) {
    CxvBytes b(size);
    std::ifstream file(path, std::ios::binary);
    file.seekg(std::streamoff(from));
    file.read(reinterpret_cast<char*>(b.data()), std::streamsize(size));
    b.resize(file ? size : size_t(std::max<std::streamsize>(file.gcount(), 0)));
    return b;
}

// One sound of a wave sound file as a file of its own: all the sounds, this one's note playing wave 0, and an archive with that wave.
CxvBytes CxvCut(const CxvVoice& voice, uint32_t sound, uint32_t& wavesAt) {
    CxvBytes& head = g_cxvHeads[voice.path.string()];
    if (head.empty()) head = CxvRead(voice.path, 0, kCxvHead);
    const uint32_t size = Cxv32(head, 8), base = Cxv32(head, 0x10) + 8;
    if (Cxv32(head, 0) != 0x52575344 || size > head.size() || sound >= Cxv32(head, base)) return {};  // RWSD
    const auto find = [&] {
        for (size_t at = (size + 31) & ~size_t(31); at + 32 <= head.size(); at += 32) if (Cxv32(head, at) == 0x52574152) return at;  // RWAR
        return size_t(0);
    };
    size_t archive = find();
    if (archive == 0 && head.size() == kCxvHead) {  // a few files have it much further back
        std::error_code ec;
        head = CxvRead(voice.path, 0, size_t(cxv_fs::file_size(voice.path, ec)));
        archive = find();
        if (archive != 0) head.resize(std::min(head.size(), archive + 0x4000));
        head.shrink_to_fit();
    }
    if (archive == 0) return {};
    const uint32_t of = base + Cxv32(head, base + 8 + 8 * size_t(sound)), notes = base + Cxv32(head, of + 20);
    if (Cxv32(head, notes) != 1) return {};
    const uint32_t note = base + Cxv32(head, notes + 8), wave = Cxv32(head, note);
    const size_t table = archive + Cxv32(head, archive + 0x10), data = archive + Cxv32(head, archive + 0x18), row = table + 12 + 12 * size_t(wave);
    if (wave >= Cxv32(head, table + 8) || row + 12 > head.size()) return {};
    const uint32_t offset = Cxv32(head, row + 4), length = Cxv32(head, row + 8);
    if (length < 0x40 || length > CxVoices::PoolSize() / 4) return {};
    const CxvBytes clip = CxvRead(voice.path, data + offset, length);
    if (clip.size() != length || Cxv32(clip, 0) != 0x52574156) return {};  // RWAV
    CxvBytes out(head.begin(), head.begin() + size);
    CxvPut32(out, note, 0);
    out.resize((out.size() + 31) & ~size_t(31));
    wavesAt = uint32_t(out.size());
    out.resize(wavesAt + 0x60 + length);
    CxvPut32(out, wavesAt, 0x52574152);
    CxvPut32(out, wavesAt + 4, 0xFEFF0100);
    CxvPut32(out, wavesAt + 8, 0x60 + length);
    CxvPut32(out, wavesAt + 12, 0x00200002);
    CxvPut32(out, wavesAt + 0x10, 0x20);
    CxvPut32(out, wavesAt + 0x14, 0x20);
    CxvPut32(out, wavesAt + 0x18, 0x40);
    CxvPut32(out, wavesAt + 0x1C, 0x20 + length);
    CxvPut32(out, wavesAt + 0x20, 0x5441424C);  // TABL: one wave
    CxvPut32(out, wavesAt + 0x24, 0x20);
    CxvPut32(out, wavesAt + 0x28, 1);
    CxvPut32(out, wavesAt + 0x2C, 0x01000000);
    CxvPut32(out, wavesAt + 0x30, 0x20);
    CxvPut32(out, wavesAt + 0x34, length);
    CxvPut32(out, wavesAt + 0x40, 0x44415441);  // DATA
    CxvPut32(out, wavesAt + 0x44, 0x20 + length);
    std::copy(clip.begin(), clip.end(), out.begin() + wavesAt + 0x60);
    return out;
}

// The clip in the pool, from the file if it is not there. A clip without data: there is none like it.
CxvClip CxvGet(const std::string& key, const CxvVoice& voice, int sound) {
    const std::string name = key + (sound < 0 ? " bank" : " " + std::to_string(sound));
    const uint32_t frame = CxvFrame();
    std::lock_guard lock(g_cxvLock);
    if (const auto known = g_cxvClips.find(name); known != g_cxvClips.end()) {
        known->second.heard = frame;
        return known->second;
    }
    uint32_t wavesAt = 0;
    CxvBytes data;
    if (sound >= 0) {
        data = CxvCut(voice, uint32_t(sound), wavesAt);
    } else {
        std::error_code ec;
        const auto size = cxv_fs::file_size(voice.path, ec);
        if (!ec && size < CxVoices::PoolSize() / 4) data = CxvRead(voice.path, 0, size_t(size));
        wavesAt = Cxv32(data, 0) == 0x52424E4B ? Cxv32(data, 8) : 0;  // RBNK
        if (Cxv32(data, wavesAt) != 0x52574152 || wavesAt == 0) data.clear();
    }
    const uint32_t at = data.empty() ? 0 : CxvPlace(uint32_t(data.size()), frame);
    if (at == 0) return {};
    std::memcpy(Memory::GetPointer(at, data.size()), data.data(), data.size());
    const CxvClip clip{at, at + wavesAt, uint32_t(data.size()), frame};
    g_cxvClips[name] = clip;
    g_cxvAt[at] = name;
    return clip;
}

// "VO_FK_JP_M3" of a voice laid out like a character with only "JP_M2" and "JP_M": the nearest there is, or -1.
int CxvLike(const std::string& character, std::string label) {
    const auto& sounds = CxvStock().sounds;
    for (int tries = 0; tries < 3; ++tries) {
        if (const auto found = sounds.find(character + "_" + label); found != sounds.end()) return int(found->second);
        if (tries == 1) return -1;
        while (!label.empty() && (std::isdigit(static_cast<unsigned char>(label.back())) || label.back() == '_')) label.pop_back();
        if (label.size() > 4 && label.ends_with("_END")) label.resize(label.size() - 4);
    }
    return -1;
}

// The voice for a stock file. False: the stock one. True without data: nothing is to be heard.
bool CxvFind(uint32_t file, int sound, bool bank, int racer, CxvClip& clip) {
    clip = {};
    const auto stock = CxvStock().files.find(file);
    if (stock == CxvStock().files.end()) return false;
    if (racer < 0 && stock->second.kind != "NPC") racer = 0;  // the player's own, from the end of the race
    if (racer < 0) return false;
    const std::string who = CxvUpper(BaseSkins::VoiceOf(uint32_t(racer)));  // "FK-23"
    if (who.empty() || who.substr(0, who.find('-')) != stock->second.character) return false;
    static const bool trace = std::getenv("MKW100_TRACE_SOUND") != nullptr;
    if (trace && racer == 0) {
        const auto label = CxvStock().labels.find({file, uint32_t(sound)});
        RT_LOGF("cx-voices", "own voice: %s_%s sound %d %s, race frame %u\n", who.c_str(), stock->second.kind.c_str(), sound, label == CxvStock().labels.end() ? "" : label->second.c_str(), CxvFrame());
    }
    if (CxvOwn().silent.contains(who)) return true;
    const std::string key = who + "_" + stock->second.kind;
    const auto& voices = bank ? CxvOwn().banks : CxvOwn().waves;
    const auto voice = voices.find(key);
    if (voice == voices.end()) return false;
    if (!bank && !voice->second.like.empty()) {
        const auto label = CxvStock().labels.find({file, uint32_t(sound)});
        sound = label == CxvStock().labels.end() ? -1 : CxvLike(voice->second.like, label->second);
        if (sound < 0) return true;
    }
    clip = CxvGet(key, voice->second, bank ? -1 : sound);
    if (clip.data == 0) {
        const uint32_t count = ++g_cxvMissed;
        if ((count & (count - 1)) == 0) RT_LOGF("cx-voices", "no clip for %s, sound %d (%u so far)\n", key.c_str(), sound, count);
    } else {
        const uint32_t count = ++g_cxvSpoken;
        if ((count & (count - 1)) == 0) RT_LOGF("cx-voices", "racer %d speaks as %s, sound %d (%u voices so far, %zu clips)\n", racer, key.c_str(), sound, count, g_cxvClips.size());
    }
    return true;
}

struct CxvInstead {  // one file's addresses while the game's function runs
    explicit CxvInstead(uint32_t file, const CxvClip& clip) { t_cxvFile = file; t_cxvData = clip.data; t_cxvWaves = clip.waves; t_cxvAsked = 0; }
    ~CxvInstead() {
        t_cxvFile = ~0u;
        static std::atomic<bool> said{false};
        if (t_cxvAsked == 0 && !said.exchange(true)) RT_LOGF("cx-voices", "the game did not ask for the file: custom voices are not heard\n");
    }
};

bool CxvStarts(CpuContext* ctx, int& before) {
    before = t_cxvRacer;
    if (!CxvOn()) return true;
    const uint32_t link = Memory::Read32(ctx->gpr[3] + kCxvLink);
    const uint32_t pointers = Memory::IsObjectRam(link) ? Memory::Read32(link) : 0;
    const uint32_t settings = Memory::IsObjectRam(pointers) ? Memory::Read32(pointers) : 0;
    if (!Memory::IsObjectRam(settings)) return true;
    const uint32_t racer = WideBytes::Read(settings + 0x10);
    if (racer >= PlayerSlots::kMaxPlayers) return true;
    t_cxvRacer = int(racer);
    if (const std::string who = BaseSkins::VoiceOf(racer); who.empty() || !CxvOwn().silent.contains(CxvUpper(who))) return true;
    t_cxvRacer = before;
    ctx->gpr[3] = 0;
    return false;
}

} // namespace

uint32_t CxVoices::PoolSize() {
    static const uint32_t size = [] {
        const char* off = std::getenv("MKW100_TEST_CX_VOICES");
        if (off != nullptr && *off == '0') return 0u;
        if (BaseSkins::VoiceFolder().empty() || CxvOwn().waves.empty() || CxvStock().sounds.empty()) return 0u;
        RT_LOGF("cx-voices", "%zu voice files, %zu banks, %zu silent characters; %zu stock voices\n", CxvOwn().waves.size(), CxvOwn().banks.size(),
                CxvOwn().silent.size(), CxvStock().sounds.size());
        return CxvNeeds();
    }();
    return size;
}

// Audio::CharacterActor::PlayCharacterSound(this, kind), and its twin for the voices at the end of the race.
extern "C" void CxVoices_Play_80864914(CpuContext* ctx) {
    int before;
    if (!CxvStarts(ctx, before)) return;
    MKW_GUEST_NEXT(80864914)(ctx);
    t_cxvRacer = before;
}
REGISTER_NATIVE_WRAPPER_AS(0x80864914, CxVoices_Play_80864914, "CxVoices_Play_80864914");

extern "C" void CxVoices_PlayEnd_80864cec(CpuContext* ctx) {
    int before;
    if (!CxvStarts(ctx, before)) return;
    MKW_GUEST_NEXT(80864CEC)(ctx);
    t_cxvRacer = before;
}
REGISTER_NATIVE_WRAPPER_AS(0x80864CEC, CxVoices_PlayEnd_80864cec, "CxVoices_PlayEnd_80864cec");

// SoundArchivePlayer::PrepareWaveSoundImpl(this, WaveSound*, SoundInfo* (file id), WaveSoundInfo* (the sound in it), ...)
extern "C" void CxVoices_PrepareWave_800a2770(CpuContext* ctx) {
    if (!CxvOn()) return MKW_GUEST_NEXT(800A2770)(ctx);
    const uint32_t file = Memory::Read32(ctx->gpr[5]);
    CxvClip clip;
    if (!CxvFind(file, int(Memory::Read32(ctx->gpr[6])), false, t_cxvRacer, clip)) return MKW_GUEST_NEXT(800A2770)(ctx);
    if (clip.data == 0) {
        ctx->gpr[3] = 4;  // as for a file that is not loaded
        return;
    }
    const uint32_t info = ctx->gpr[6], stock = Memory::Read32(info);
    std::string name;
    {
        std::lock_guard lock(g_cxvLock);
        name = g_cxvAt[clip.data];
    }
    Memory::Write32(info, uint32_t(std::atoi(name.c_str() + name.rfind(' ') + 1)));  // another number with another character's layout
    {
        CxvInstead instead(file, clip);
        MKW_GUEST_NEXT(800A2770)(ctx);
    }
    Memory::Write32(info, stock);
}
REGISTER_NATIVE_WRAPPER_AS(0x800A2770, CxVoices_PrepareWave_800a2770, "CxVoices_PrepareWave_800a2770");

// WsdCallback::GetWaveSoundData(this, info, note, wave, the sound file, sound, note number, file id): the sound thread, as the note begins.
extern "C" void CxVoices_WaveData_800a2c80(CpuContext* ctx) {
    const uint32_t data = ctx->gpr[7];
    if (data - kCxvPool >= CxVoices::PoolSize()) return MKW_GUEST_NEXT(800A2C80)(ctx);
    CxvClip clip;
    {
        std::lock_guard lock(g_cxvLock);
        const auto at = g_cxvAt.find(data);
        if (at != g_cxvAt.end()) clip = g_cxvClips[at->second];
    }
    if (clip.data == 0) {
        ctx->gpr[3] = 0;
        return;
    }
    CxvInstead instead(ctx->gpr[10], clip);
    MKW_GUEST_NEXT(800A2C80)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x800A2C80, CxVoices_WaveData_800a2c80, "CxVoices_WaveData_800a2c80");

// SoundArchivePlayer::PrepareSeqImpl(this, SeqSound*, ...): remembers whose sequence it is, for its notes.
extern "C" void CxVoices_PrepareSeq_800a2260(CpuContext* ctx) {
    if (CxvOn()) {
        std::lock_guard lock(g_cxvLock);
        if (t_cxvRacer >= 0) g_cxvSequences[ctx->gpr[4] + kCxvPlayerInSound] = uint32_t(t_cxvRacer); else g_cxvSequences.erase(ctx->gpr[4] + kCxvPlayerInSound);
    }
    MKW_GUEST_NEXT(800A2260)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x800A2260, CxVoices_PrepareSeq_800a2260, "CxVoices_PrepareSeq_800a2260");

// SeqNoteOnCallback::NoteOn(this, SeqPlayer*, bank, note)
extern "C" void CxVoices_NoteOn_800a2b50(CpuContext* ctx) {
    int racer = -1;
    if (CxvOn()) {
        std::lock_guard lock(g_cxvLock);
        const auto whose = g_cxvSequences.find(ctx->gpr[4]);
        if (whose != g_cxvSequences.end()) racer = int(whose->second);
    }
    const int before = t_cxvRacer;
    t_cxvRacer = racer < 0 ? before : -2 - racer;  // GetFileAddress below: a bank for this racer
    MKW_GUEST_NEXT(800A2B50)(ctx);
    t_cxvRacer = before;
}
REGISTER_NATIVE_WRAPPER_AS(0x800A2B50, CxVoices_NoteOn_800a2b50, "CxVoices_NoteOn_800a2b50");

// SoundArchivePlayer::GetFileAddress / GetFileWaveDataAddress(this, file id)
extern "C" void CxVoices_File_800a1560(CpuContext* ctx) {
    CxvClip clip;
    if (t_cxvFile == ctx->gpr[4]) {
        ++t_cxvAsked;
        ctx->gpr[3] = t_cxvData;
    } else if (t_cxvRacer <= -2 && CxvFind(ctx->gpr[4], -1, true, -2 - t_cxvRacer, clip)) {
        ctx->gpr[3] = clip.data;  // 0: silent
    } else {
        MKW_GUEST_NEXT(800A1560)(ctx);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x800A1560, CxVoices_File_800a1560, "CxVoices_File_800a1560");

extern "C" void CxVoices_Waves_800a16b0(CpuContext* ctx) {
    CxvClip clip;
    if (t_cxvFile == ctx->gpr[4]) {
        ++t_cxvAsked;
        ctx->gpr[3] = t_cxvWaves;
    } else if (t_cxvRacer <= -2 && CxvFind(ctx->gpr[4], -1, true, -2 - t_cxvRacer, clip)) {
        ctx->gpr[3] = clip.waves;
    } else {
        MKW_GUEST_NEXT(800A16B0)(ctx);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x800A16B0, CxVoices_Waves_800a16b0, "CxVoices_Waves_800a16b0");
