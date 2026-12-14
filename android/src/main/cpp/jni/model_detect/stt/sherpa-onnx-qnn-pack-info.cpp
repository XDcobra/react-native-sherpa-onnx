#include "sherpa-onnx-qnn-pack-info.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>

#include "sherpa-onnx-qnn-binary-info.h"
#include "ort/QnnRuntime.h"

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
        }
    }
    return out;
}

QnnPackInfo ReadQnnPackInfo(const std::vector<std::string>& binaryCandidates, const std::string& infoTxtPath) {
    QnnPackInfo info;
    std::vector<std::string> bins;
    for (const std::string& p : binaryCandidates) {
        if (p.find(',') == std::string::npos) bins.push_back(p);
    }
    std::string info_text;
    bool has_info_txt = false;
    if (!infoTxtPath.empty()) {
        std::ifstream in(infoTxtPath);
        if (in) {
            has_info_txt = true;
            info_text.assign(kMaxInfoTxtBytes, '\0');
            in.read(&info_text[0], static_cast<std::streamsize>(info_text.size()));
            info_text.resize(static_cast<size_t>(in.gcount()));
        }
    }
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
    std::optional<uint32_t> id;
    std::string status, detail;
    bool mixed = false;
    // One library load and one interface lookup for all binaries of the pack.
    for (const QnnBinaryInfo& b : ReadQnnBinaryInfos(bins)) {
        if (b.status != "ok" || !b.socModelId) {
            if (status.empty()) {
                status = b.status == "ok" ? "info_failed" : b.status;
                detail = b.detail;
            }
            continue;
        }
        if (!id) {
            id = b.socModelId;
        } else if (*id != *b.socModelId) {
            mixed = true;
        }
    }
    if (mixed) {
        info.binaryInfo = "mixed_soc";
    } else if (id && status.empty()) {
        info.binaryInfo = "ok";
        info.socModelId = id;
        if (const sherpa_onnx::QnnSoc* soc = sherpa_onnx::FindQnnSocById(*id)) {
            info.socModel = soc->name;
            info.htpArch = soc->htp_arch;
        }
    } else {
        info.binaryInfo = status.empty() ? "info_failed" : status;
        info.binaryInfoDetail = detail;
    }

    if (has_info_txt) {
        const QnnInfoTxt parsed = ParseQnnInfoTxt(info_text);
        info.inputWindowSec = parsed.numSeconds;
        info.inputFrames = parsed.numFrames;
    }
    return info;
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
