// mkw100: where Worldwide VR past 9999 is kept (netplay_vr.h): <nand_root>/mkw100/online_vr.txt,
// next to the save it belongs to (a copied NAND folder takes its VR along). Text, one line a licence,
// so a player can read or fix it; written whole to a temporary file and renamed over the old one.
#include "netplay_vr.h"

#include "runtime_log.h"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>

const std::filesystem::path& GetNandBasePath();  // storage/nand_fs.cpp

namespace NetplayVr {
namespace {

constexpr uint32_t kVrFileLicences = 4;
struct VrFileEntry {
    bool used = false;
    uint32_t profile = 0;
    uint32_t vr = 0;
};
std::array<VrFileEntry, kVrFileLicences> g_vrFileEntries{};
bool g_vrFileLoaded = false;

std::filesystem::path FilePath() {
    return GetNandBasePath() / "mkw100" / "online_vr.txt";
}

void ReadFile() {
    if (g_vrFileLoaded) return;
    g_vrFileLoaded = true;
    std::ifstream in(FilePath());
    std::string line;
    while (std::getline(in, line)) {
        uint32_t licence = kVrFileLicences, profile = 0, vr = 0;
        std::istringstream words(line);
        std::string word;
        bool haveVr = false;
        while (words >> word) {
            const size_t eq = word.find('=');
            if (eq == std::string::npos) continue;
            const std::string key = word.substr(0, eq);
            const unsigned long value = std::strtoul(word.c_str() + eq + 1, nullptr, 10);
            if (key == "licence") licence = uint32_t(value);
            else if (key == "profile") profile = uint32_t(value);
            else if (key == "vr") { vr = uint32_t(std::min<unsigned long>(value, kMaxVr)); haveVr = true; }
        }
        if (licence >= kVrFileLicences || !haveVr) continue;
        g_vrFileEntries[licence] = {true, profile, Clamp(vr)};
    }
}

void WriteFile() {
    const std::filesystem::path path = FilePath();
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    const std::filesystem::path temp = path.string() + ".tmp";
    {
        std::ofstream out(temp, std::ios::trunc);
        out << "# MKW100 Worldwide VR (1-" << kMaxVr << "), one line a licence; the save's own VR shows at most "
            << kLicenceMaxVr << "\n";
        for (uint32_t i = 0; i < kVrFileLicences; ++i) {
            if (!g_vrFileEntries[i].used) continue;
            out << "licence=" << i << " profile=" << g_vrFileEntries[i].profile << " vr=" << g_vrFileEntries[i].vr << "\n";
        }
        if (!out) {
            RT_LOGF("netplay", "vr: could not write %s\n", temp.string().c_str());
            return;
        }
    }
    std::filesystem::rename(temp, path, error);
    if (error) RT_LOGF("netplay", "vr: could not replace %s (%s)\n", path.string().c_str(), error.message().c_str());
}

} // namespace

uint32_t Load(uint32_t licence, uint32_t profileId, uint16_t licenceVr) {
    ReadFile();
    if (licence < kVrFileLicences && g_vrFileEntries[licence].used && g_vrFileEntries[licence].profile == profileId)
        return g_vrFileEntries[licence].vr;
    // Tests: a licence without a line starts at this VR instead (headless games past 9999).
    static const uint32_t testVr = [] {
        const char* text = std::getenv("MKW100_NETPLAY_TEST_VR");
        return text ? uint32_t(std::strtoul(text, nullptr, 10)) : 0u;
    }();
    if (testVr) return Clamp(testVr);
    // Not raced past 9999 yet (or another licence in that slot): the save's own VR, 1:1.
    return licenceVr >= kMinVr && licenceVr <= kLicenceMaxVr ? licenceVr : kStartVr;
}

void Save(uint32_t licence, uint32_t profileId, uint32_t vr) {
    if (licence >= kVrFileLicences) return;
    ReadFile();
    VrFileEntry& entry = g_vrFileEntries[licence];
    vr = Clamp(vr);
    if (entry.used && entry.profile == profileId && entry.vr == vr) return;
    entry = {true, profileId, vr};
    WriteFile();
}

} // namespace NetplayVr
