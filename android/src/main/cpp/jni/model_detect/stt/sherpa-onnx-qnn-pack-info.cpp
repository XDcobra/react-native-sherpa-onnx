#include "sherpa-onnx-qnn-pack-info.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

namespace sherpaonnx {
namespace model_detect {

namespace {

constexpr size_t kHeaderSize = 192;
constexpr size_t kSocIdOffset = 0xBC;
// Big-endian 32-bit words 2, 3, 0, 1 (versions of the container).
constexpr uint8_t kMagic[16] = {0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 1};

// Upstream sherpa-onnx scripts/qnn/device_info.py (Chipset, HtpArch).
constexpr QnnSocEntry kSocs[] = {
    {35, "SM8350", "V68"}, {36, "SM8450", "V69"}, {39, "SA8295", "V68"}, {42, "SM8475", "V69"},
    {43, "SM8550", "V73"}, {52, "SA8255", "V73"}, {57, "SM8650", "V75"}, {69, "SM8750", "V79"},
    {77, "QCS9100", "V73"}, {87, "SM8850", "V81"},
};

std::string BaseNameLower(const std::string& path) {
    const size_t slash = path.find_last_of('/');
    std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::tolower(c); });
    return name;
}

int RoleRank(const std::string& nameLower) {
    static const char* const order[] = {"model.bin", "encoder.bin", "predictor.bin", "decoder.bin", "joiner.bin"};
    for (size_t i = 0; i < sizeof(order) / sizeof(order[0]); ++i) {
        if (nameLower == order[i]) return static_cast<int>(i);
    }
    return 100;
}

std::string Trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

}  // namespace

const QnnSocEntry* FindQnnSocById(uint32_t id) {
    for (const QnnSocEntry& e : kSocs) {
        if (e.id == id) return &e;
    }
    return nullptr;
}

bool IsQnnContextBinaryHeader(const uint8_t* data, size_t size) {
    return data != nullptr && size >= kHeaderSize && std::memcmp(data, kMagic, sizeof(kMagic)) == 0;
}

bool ParseQnnContextBinarySocId(const uint8_t* data, size_t size, uint32_t* soc_id) {
    if (!IsQnnContextBinaryHeader(data, size)) return false;
    const uint8_t* p = data + kSocIdOffset;
    const uint32_t id = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
                        (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
    if (soc_id) *soc_id = id;
    return true;
}

bool ReadQnnContextBinarySocId(const std::string& path, uint32_t* soc_id) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    uint8_t buf[kHeaderSize];
    in.read(reinterpret_cast<char*>(buf), sizeof(buf));
    if (static_cast<size_t>(in.gcount()) != sizeof(buf)) return false;
    return ParseQnnContextBinarySocId(buf, sizeof(buf), soc_id);
}

QnnInfoTxt ParseQnnInfoTxt(const std::string& text) {
    QnnInfoTxt out;
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = Trim(line.substr(0, eq));
        std::string value = Trim(line.substr(eq + 1));
        if (key == "num_seconds") {
            if (!value.empty() && (value.back() == 's' || value.back() == 'S')) value.pop_back();
            char* end = nullptr;
            const double v = std::strtod(value.c_str(), &end);
            if (end != value.c_str() && *end == '\0' && v > 0 && v < 3600) out.numSeconds = v;
        } else if (key == "num_frames") {
            char* end = nullptr;
            const long v = std::strtol(value.c_str(), &end, 10);
            if (end != value.c_str() && *end == '\0' && v > 0 && v < 10000000) out.numFrames = static_cast<int>(v);
        }
    }
    return out;
}

QnnPackInfo ReadQnnPackInfo(const std::vector<std::string>& binaryCandidates, const std::string& infoTxtPath) {
    QnnPackInfo info;
    std::optional<uint32_t> soc_id;
    bool soc_consistent = true;
    for (const std::string& path : binaryCandidates) {
        uint32_t id = 0;
        if (!ReadQnnContextBinarySocId(path, &id)) continue;
        info.contextBinaries.push_back(path);
        if (!soc_id) {
            soc_id = id;
        } else if (*soc_id != id) {
            soc_consistent = false;
        }
    }
    std::stable_sort(info.contextBinaries.begin(), info.contextBinaries.end(),
                     [](const std::string& a, const std::string& b) {
                         const std::string na = BaseNameLower(a), nb = BaseNameLower(b);
                         const int ra = RoleRank(na), rb = RoleRank(nb);
                         return ra != rb ? ra < rb : na < nb;
                     });
    if (soc_id && soc_consistent) {
        if (const QnnSocEntry* entry = FindQnnSocById(*soc_id)) {
            info.socModel = entry->soc;
            info.htpArch = entry->htpArch;
        }
    }
    if (info.Found() && !infoTxtPath.empty()) {
        std::ifstream in(infoTxtPath);
        if (in) {
            std::ostringstream ss;
            ss << in.rdbuf();
            const QnnInfoTxt parsed = ParseQnnInfoTxt(ss.str());
            info.inputWindowSec = parsed.numSeconds;
            info.inputFrames = parsed.numFrames;
        }
    }
    return info;
}

std::map<std::string, std::string> QnnPackInfoToMap(const QnnPackInfo& info) {
    std::map<std::string, std::string> out;
    if (!info.Found()) return out;
    if (info.socModel) out["socModel"] = *info.socModel;
    if (info.htpArch) out["htpArch"] = *info.htpArch;
    if (info.inputWindowSec) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%g", *info.inputWindowSec);
        out["inputWindowSec"] = buf;
    }
    if (info.inputFrames) out["inputFrames"] = std::to_string(*info.inputFrames);
    std::string joined;
    for (const std::string& p : info.contextBinaries) {
        if (!joined.empty()) joined += ",";
        joined += p;
    }
    out["contextBinaries"] = joined;
    return out;
}

}  // namespace model_detect
}  // namespace sherpaonnx
