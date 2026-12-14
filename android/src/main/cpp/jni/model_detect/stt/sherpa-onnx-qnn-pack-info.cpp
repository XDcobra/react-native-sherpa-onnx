#include "sherpa-onnx-qnn-pack-info.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>

#include "sherpa-onnx-qnn-binary-info.h"
#include "ort/QnnRuntime.h"
#include "sherpa-onnx-stt-qnn.h"

namespace sherpaonnx {
namespace model_detect {

namespace {

constexpr size_t kMaxInfoTxtBytes = 64 * 1024;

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

QnnInfoTxt ParseQnnInfoTxt(const std::string& text) {
    QnnInfoTxt out;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = Trim(line.substr(0, eq));
        std::string value = Trim(line.substr(eq + 1));
        if (key == "num_seconds") {
            if (!value.empty() && (value.back() == 's' || value.back() == 'S')) value.pop_back();
            char* e = nullptr;
            const double v = std::strtod(value.c_str(), &e);
            if (e != value.c_str() && *e == '\0' && v > 0 && v < 3600) out.numSeconds = v;
        } else if (key == "num_frames") {
            char* e = nullptr;
            const long v = std::strtol(value.c_str(), &e, 10);
            if (e != value.c_str() && *e == '\0' && v > 0 && v < 10000000) out.numFrames = static_cast<int>(v);
        } else if (key == "chunk_size" || key == "chunk_size_ms") {
            out.streaming = true;
            bool ms = key == "chunk_size_ms";
            if (value.size() > 2 && (value.compare(value.size() - 2, 2, "ms") == 0 ||
                                     value.compare(value.size() - 2, 2, "MS") == 0)) {
                value.resize(value.size() - 2);
                ms = true;
            }
            char* e = nullptr;
            const long v = std::strtol(value.c_str(), &e, 10);
            if (ms && e != value.c_str() && *e == '\0' && v > 0 && v < 600000) out.chunkMs = static_cast<int>(v);
        }
    }
    return out;
}

namespace {
/** Up to kMaxInfoTxtBytes of `path`; false when it cannot be opened. */
bool ReadInfoTxt(const std::string& path, std::string* text) {
    std::ifstream in(path);
    if (!in) return false;
    text->assign(kMaxInfoTxtBytes, '\0');
    in.read(&(*text)[0], static_cast<std::streamsize>(text->size()));
    text->resize(static_cast<size_t>(in.gcount()));
    return true;
}
}  // namespace

QnnInfoTxt ReadQnnInfoTxtNextTo(const std::string& contextBinary) {
    const size_t slash = contextBinary.find_last_of('/');
    if (slash == std::string::npos) return QnnInfoTxt{};
    std::string text;
    if (!ReadInfoTxt(contextBinary.substr(0, slash) + "/info.txt", &text)) return QnnInfoTxt{};
    return ParseQnnInfoTxt(text);
}

int32_t QnnStreamingChunkFrames(const std::string& encoderContextBinary) {
    const QnnInfoTxt info = ReadQnnInfoTxtNextTo(encoderContextBinary);
    return info.streaming && info.chunkMs ? static_cast<int32_t>(*info.chunkMs / 10) : 0;
}

QnnPackInfo ReadQnnPackInfo(const std::vector<std::string>& binaryCandidates, const std::string& infoTxtPath) {
    QnnPackInfo info;
    std::vector<std::string> bins;
    for (const std::string& p : binaryCandidates) {
        if (p.find(',') == std::string::npos) bins.push_back(p);
    }
    std::string info_text;
    const bool has_info_txt = !infoTxtPath.empty() && ReadInfoTxt(infoTxtPath, &info_text);
    bool has_role = false;
    for (const std::string& p : bins) has_role = has_role || RoleRank(BaseNameLower(p)) < 100;
    if (bins.empty() || (!has_role && !has_info_txt)) return info;

    std::stable_sort(bins.begin(), bins.end(), [](const std::string& a, const std::string& b) {
        const std::string na = BaseNameLower(a), nb = BaseNameLower(b);
        const int ra = RoleRank(na), rb = RoleRank(nb);
        return ra != rb ? ra < rb : na < nb;
    });
    info.contextBinaries = bins;

    // The SoC: only what the QNN System API says, and only when every binary says the same.
    const QnnBinariesTarget target = ReadQnnBinariesTarget(bins);
    info.binaryInfo = target.status;
    if (target.status == "ok") {
        info.socModelId = target.socModelId;
        if (const sherpa_onnx::QnnSoc* soc = sherpa_onnx::FindQnnSocById(*target.socModelId)) {
            info.socModel = soc->name;
            info.htpArch = soc->htp_arch;
        }
    } else {
        info.binaryInfoDetail = target.detail;
    }

    info.hasInfoTxt = has_info_txt;
    if (has_info_txt) {
        const QnnInfoTxt parsed = ParseQnnInfoTxt(info_text);
        info.inputWindowSec = parsed.numSeconds;
        info.inputFrames = parsed.numFrames;
        info.streaming = parsed.streaming;
        info.chunkMs = parsed.chunkMs;
    }
    return info;
}

QnnPackInfo FindQnnPack(const std::vector<FileEntry>& files, const std::string& modelDir) {
    std::string dir = modelDir;
    while (dir.size() > 1 && dir.back() == '/') dir.pop_back();
    std::map<std::string, std::vector<std::string>> binsByDir;
    for (const auto& entry : files) {
        if (entry.nameLower.size() < 4 || entry.nameLower.compare(entry.nameLower.size() - 4, 4, ".bin") != 0) continue;
        const size_t slash = entry.path.find_last_of('/');
        if (slash == std::string::npos) continue;
        binsByDir[entry.path.substr(0, slash)].push_back(entry.path);
    }
    QnnPackInfo info;
    auto own = binsByDir.find(dir);
    if (own != binsByDir.end()) info = ReadQnnPackInfo(own->second, dir + "/info.txt");
    if (info.Found()) return info;
    int nested = 0;
    QnnPackInfo nestedInfo;
    for (const auto& kv : binsByDir) {
        const size_t slash = kv.first.find_last_of('/');
        if (slash == std::string::npos || kv.first.substr(0, slash) != dir) continue;
        QnnPackInfo candidate = ReadQnnPackInfo(kv.second, kv.first + "/info.txt");
        if (candidate.Found()) {
            ++nested;
            nestedInfo = candidate;
        }
    }
    return nested == 1 ? nestedInfo : QnnPackInfo();
}

SttQnnPaths QnnPackRolePaths(const QnnPackInfo& info) {
    SttQnnPaths out;
    for (const std::string& path : info.contextBinaries) {
        const std::string name = BaseNameLower(path);
        for (SttQnnRole role : {SttQnnRole::kModel, SttQnnRole::kEncoder, SttQnnRole::kPredictor,
                                SttQnnRole::kDecoder, SttQnnRole::kJoiner}) {
            if (name == SttQnnRoleFileName(role)) SttQnnRolePath(out, role) = path;
        }
    }
    // A pack of one context binary without a role name is the model (the structure rule of
    // ReadQnnPackInfo accepted it through its info.txt).
    if (out.Empty() && info.contextBinaries.size() == 1) out.model = info.contextBinaries[0];
    return out;
}

std::map<std::string, std::string> QnnPackInfoToMap(const QnnPackInfo& info) {
    std::map<std::string, std::string> out;
    if (!info.Found()) return out;
    if (info.socModel) out["socModel"] = *info.socModel;
    if (info.htpArch) out["htpArch"] = *info.htpArch;
    if (info.socModelId) out["socModelId"] = std::to_string(*info.socModelId);
    out["binaryInfo"] = info.binaryInfo;
    if (!info.binaryInfoDetail.empty()) out["binaryInfoDetail"] = info.binaryInfoDetail;
    if (info.inputWindowSec) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%g", *info.inputWindowSec);
        out["inputWindowSec"] = buf;
    }
    if (info.inputFrames) out["inputFrames"] = std::to_string(*info.inputFrames);
    if (info.streaming) out["streaming"] = "true";
    if (info.chunkMs) out["chunkMs"] = std::to_string(*info.chunkMs);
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
