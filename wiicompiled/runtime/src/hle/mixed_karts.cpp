// mkw100: any character in any vehicle.
//
// A racer's models are one file, Race/Kart/<vehicle>-<character>.szs (with _2 and _4 for the versions with less detail), and the disc
// has one only where the weight classes match. Such a file is a U8 archive of kart_model.brres (the vehicle in that character's paint),
// driver_model.brres (the character with its moves) and IKParam.ikp (its limbs). The last two are the same in every kart of a
// character, and the same in every bike. So the missing file is made here from two of the player's own: that vehicle as painted for a character it is made for,
// and the character from a file of its own. Nothing of the game is shipped.
//
// The files a race needs (--race-player, --race-rivals) are written to UserData/MixedKarts when the game starts its disc, and added to
// the disc index as /Race/Kart files (dvd.cpp); the game then finds them like its own. Where a character sits in a vehicle comes from
// kartDriverDispParam.bin in Common.szs, [vehicle][character]: the disc has 642 of the 864 filled, every character in the Sprinter
// among them. A pair without a seat is refused.
//
// Base game only: the mods bring their own vehicles and characters.

#include "hle/mixed_karts.h"

#include "runtime_config.h"
#include "runtime_log.h"
#include "runtime_product.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

namespace MixedKarts {
namespace {

namespace fs = std::filesystem;
using MixedBytes = std::vector<uint8_t>;

constexpr int kMixedCharacters = 24, kMixedVehicles = 36;
// By character id: the name in the file, and 0 small, 1 medium, 2 large.
constexpr std::array<const char*, kMixedCharacters> kMixedNames{{"mr", "bpc", "wl", "kp", "bds", "ka", "bmr", "lg", "ko", "dk", "ys", "wr",
    "blg", "kk", "nk", "ds", "pc", "ca", "dd", "kt", "jr", "bk", "fk", "rs"}};
constexpr std::array<uint8_t, kMixedCharacters> kMixedClass{{1, 0, 2, 2, 0, 0, 0, 1, 0, 2, 1, 2, 0, 0, 0, 1, 1, 1, 1, 2, 1, 2, 2, 2}};
// Whose paint a vehicle of another class wears: small, medium and large ones that go together.
constexpr std::array<std::array<uint8_t, 3>, 8> kMixedPaint{{{6, 0, 11}, {12, 7, 2}, {1, 16, 23}, {4, 15, 22}, {14, 10, 21}, {5, 20, 3}, {8, 18, 9}, {13, 17, 19}}};
constexpr std::array<const char*, 3> kMixedDetail{{"", "_2", "_4"}};
constexpr uint32_t kMixedSeatRow = 0xA80, kMixedSeat = 0x38;  // kartDriverDispParam.bin after its count

bool g_mixedOn = false;
std::set<std::pair<int, int>> g_mixedPairs;  // vehicle, character

std::string MixedVehicleName(int vehicle) {
    constexpr std::array<const char*, 6> kinds{{"df", "a", "b", "c", "d", "e"}};
    return std::string(1, "sml"[vehicle % 3]) + kinds[size_t(vehicle % 18 / 3)] + (vehicle < 18 ? "_kart" : "_bike");
}

uint32_t MixedRead32(const MixedBytes& b, size_t at) {
    if (at + 4 > b.size()) throw std::runtime_error("a file ends too early");
    return uint32_t(b[at]) << 24 | uint32_t(b[at + 1]) << 16 | uint32_t(b[at + 2]) << 8 | b[at + 3];
}
void MixedWrite32(MixedBytes& b, size_t at, uint32_t value) {
    for (int i = 0; i < 4; ++i) b[at + size_t(i)] = uint8_t(value >> (24 - 8 * i));
}

MixedBytes MixedLoad(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot read " + path.filename().string());
    const MixedBytes in{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    if (in.size() < 16 || std::memcmp(in.data(), "Yaz0", 4) != 0) throw std::runtime_error(path.filename().string() + " is not a Yaz0 file");
    const uint32_t size = MixedRead32(in, 4);
    if (size > 32u << 20) throw std::runtime_error(path.filename().string() + " is too big");
    MixedBytes out;
    out.reserve(size);
    size_t at = 16;
    const auto next = [&]() -> uint8_t {
        if (at >= in.size()) throw std::runtime_error(path.filename().string() + " ends too early");
        return in[at++];
    };
    while (out.size() < size) {
        const uint8_t plain = next();
        for (int bit = 7; bit >= 0 && out.size() < size; --bit) {
            if (plain >> bit & 1) { out.push_back(next()); continue; }
            const uint32_t high = next(), low = next(), back = ((high & 15) << 8 | low) + 1;
            uint32_t length = high >> 4;
            length = length == 0 ? next() + 0x12u : length + 2;
            if (back > out.size()) throw std::runtime_error(path.filename().string() + " is damaged");
            for (; length != 0 && out.size() < size; --length) out.push_back(out[out.size() - back]);
        }
    }
    return out;
}

// Yaz0 without any repeats taken out: the game unpacks it like every other.
void MixedSave(const fs::path& path, const MixedBytes& data) {
    MixedBytes out(16, 0);
    std::memcpy(out.data(), "Yaz0", 4);
    MixedWrite32(out, 4, uint32_t(data.size()));
    out.reserve(16 + data.size() + data.size() / 8 + 1);
    for (size_t at = 0; at < data.size(); at += 8) {
        out.push_back(0xFF);
        out.insert(out.end(), data.begin() + ptrdiff_t(at), data.begin() + ptrdiff_t(std::min(at + 8, data.size())));
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size()));
    if (!file.flush()) throw std::runtime_error("cannot write " + path.string());
}

struct MixedNode { size_t at; std::string name; uint32_t data, size; };
std::vector<MixedNode> MixedFiles(const MixedBytes& u8) {
    if (MixedRead32(u8, 0) != 0x55AA382Du) throw std::runtime_error("a kart file is no U8 archive");
    const size_t root = MixedRead32(u8, 4), count = MixedRead32(u8, root + 8), names = root + 12 * count;
    std::vector<MixedNode> files;
    for (size_t i = 1; i < count; ++i) {
        const size_t at = root + 12 * i;
        const uint32_t kind = MixedRead32(u8, at);
        if (kind >> 24 != 0) continue;  // a folder
        MixedNode node{at, "", MixedRead32(u8, at + 4), MixedRead32(u8, at + 8)};
        for (size_t c = names + (kind & 0xFFFFFF); c < u8.size() && u8[c] != 0; ++c) node.name += char(u8[c]);
        if (size_t(node.data) + node.size > u8.size()) throw std::runtime_error("a kart file is damaged");
        files.push_back(std::move(node));
    }
    return files;
}

// `kart` with its driver and limbs from `driver`.
MixedBytes MixedJoin(const MixedBytes& kart, const MixedBytes& driver) {
    const std::vector<MixedNode> ours = MixedFiles(kart), theirs = MixedFiles(driver);
    uint32_t start = uint32_t(kart.size());
    for (const MixedNode& node : ours) start = std::min(start, node.data);
    MixedBytes out(kart.begin(), kart.begin() + ptrdiff_t(start));
    uint32_t taken = 0;
    for (const MixedNode& node : ours) {
        const bool swap = node.name == "driver_model.brres" || node.name == "IKParam.ikp";
        const MixedBytes* from = &kart;
        MixedNode part = node;
        if (swap) {
            const auto other = std::find_if(theirs.begin(), theirs.end(), [&](const MixedNode& n) { return n.name == node.name; });
            if (other == theirs.end() && node.name == "IKParam.ikp") {
                // King Boo has no limbs, and his files no such part. The kart's own names bones he does not have, so the game must not
                // find it: the first letter of its name goes.
                const size_t names = MixedRead32(kart, 4) + 12 * size_t(MixedRead32(kart, MixedRead32(kart, 4) + 8));
                out[names + (MixedRead32(kart, node.at) & 0xFFFFFF)] = 'x';
                ++taken;
                out.resize((out.size() + 31) & ~size_t(31), 0);
                MixedWrite32(out, node.at + 4, uint32_t(out.size()));
                MixedWrite32(out, node.at + 8, 0);
                continue;
            }
            if (other == theirs.end()) throw std::runtime_error("a driver's file has no " + node.name);
            from = &driver;
            part = *other;
            ++taken;
        }
        out.resize((out.size() + 31) & ~size_t(31), 0);
        MixedWrite32(out, node.at + 4, uint32_t(out.size()));
        MixedWrite32(out, node.at + 8, part.size);
        out.insert(out.end(), from->begin() + ptrdiff_t(part.data), from->begin() + ptrdiff_t(part.data) + part.size);
    }
    if (taken != 2) throw std::runtime_error("a kart file has no driver");
    out.resize((out.size() + 31) & ~size_t(31), 0);
    return out;
}

bool MixedHasSeat(const MixedBytes& common, int vehicle, int character) {
    for (const MixedNode& node : MixedFiles(common)) {
        if (node.name != "kartDriverDispParam.bin") continue;
        const size_t seat = node.data + 4 + size_t(vehicle) * kMixedSeatRow + size_t(character) * kMixedSeat;
        return seat + kMixedSeat <= node.data + node.size && std::any_of(common.begin() + ptrdiff_t(seat), common.begin() + ptrdiff_t(seat + kMixedSeat), [](uint8_t b) { return b != 0; });
    }
    return false;
}

} // namespace
} // namespace MixedKarts

bool MixedKarts::On() { return g_mixedOn && !RuntimeProduct::IsRetroRewind(); }

bool MixedKarts::ParseArgument(std::string_view arg) {
    if (arg != "--race-any-vehicle") return false;
    g_mixedOn = true;
    return true;
}

void MixedKarts::Use(int character, int vehicle) {
    if (!On() || vehicle < 0 || vehicle >= kMixedVehicles) return;
    for (int c = 0; c < kMixedCharacters; ++c) {
        if ((character < 0 || character == c) && kMixedClass[size_t(c)] != vehicle % 3) g_mixedPairs.insert({vehicle, c});
    }
}

MixedKarts::Files MixedKarts::Make(const fs::path& discRoot) {
    if (!On() || g_mixedPairs.empty()) return {};
    try {
        const fs::path karts = discRoot / "files" / "Race" / "Kart", folder = RuntimeConfigFile::ApplicationDataDirectory() / "MixedKarts";
        fs::create_directories(folder);
        const MixedBytes common = MixedLoad(discRoot / "files" / "Race" / "Common.szs");
        std::map<std::string, MixedBytes> loaded;
        const auto disc = [&](const std::string& name) -> const MixedBytes& {
            const auto found = loaded.find(name);
            return found != loaded.end() ? found->second : loaded.emplace(name, MixedLoad(karts / name)).first->second;
        };
        uint32_t made = 0;
        for (const auto& [vehicle, character] : g_mixedPairs) {
            if (!MixedHasSeat(common, vehicle, character)) {
                throw std::runtime_error("the game has no seat for " + std::string(kMixedNames[size_t(character)]) + " in " + MixedVehicleName(vehicle));
            }
            const size_t own = kMixedClass[size_t(character)], theirs = size_t(vehicle % 3);
            const auto paint = std::find_if(kMixedPaint.begin(), kMixedPaint.end(), [&](const auto& row) { return row[own] == character; });
            const std::string kart = MixedVehicleName(vehicle) + "-", driver = MixedVehicleName(vehicle / 18 * 18 + int(own)) + "-" + kMixedNames[size_t(character)];
            for (const char* detail : kMixedDetail) {
                const std::string painted = kart + kMixedNames[(*paint)[theirs]] + detail + ".szs";
                if (!fs::exists(karts / painted)) continue;  // the Honeycoupe has no _2
                MixedSave(folder / (kart + kMixedNames[size_t(character)] + detail + ".szs"), MixedJoin(disc(painted), disc(driver + detail + ".szs")));
                ++made;
            }
        }
        RT_LOGF("mixed-karts", "any character in any vehicle: %u files for %u pairs\n", made, uint32_t(g_mixedPairs.size()));
        return {folder, ""};
    } catch (const std::exception& e) {
        return {std::nullopt, e.what()};
    }
}
