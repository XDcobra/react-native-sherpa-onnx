#include "sherpa-onnx-stt-qnn-config.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "ort/QnnRuntime.h"
#include "sherpa-onnx-stt-qnn.h"
#include "sherpa-onnx-qnn-binary-info.h"

namespace sherpaonnx {

namespace {

sherpa_onnx::cxx::QnnConfig* FamilyQnnConfig(SttModelKind kind,
                                             sherpa_onnx::cxx::OfflineModelConfig* m) {
    switch (kind) {
        case SttModelKind::kSenseVoice: return &m->sense_voice.qnn_config;
        case SttModelKind::kZipformerCtc: return &m->zipformer_ctc.qnn_config;
        case SttModelKind::kNemoCtc: return &m->nemo_ctc.qnn_config;
        case SttModelKind::kParaformer: return &m->paraformer.qnn_config;
        case SttModelKind::kTransducer:
        case SttModelKind::kNemoTransducer: return &m->transducer.qnn_config;
        case SttModelKind::kWhisper: return &m->whisper.qnn_config;
        case SttModelKind::kMoonshine: return &m->moonshine.qnn_config;
        default: return nullptr;
    }
}

sherpa_onnx::cxx::QnnConfig* FamilyQnnConfig(OnlineSttModelKind kind,
                                             sherpa_onnx::cxx::OnlineModelConfig* m) {
    switch (kind) {
        case OnlineSttModelKind::kTransducer:
        case OnlineSttModelKind::kNemoTransducer: return &m->transducer.qnn_config;
        default: return nullptr;
    }
}

void Fill(sherpa_onnx::cxx::QnnConfig* q, const std::vector<SttQnnRole>& roles,
          const SttQnnPaths& paths) {
    q->backend_lib = sherpa_onnx::QnnBackendLibrary();
    q->system_lib = sherpa_onnx::QnnSystemLibrary();
    std::string joined;
    for (const std::string& p : SttQnnContextBinaries(roles, paths)) {
        if (!joined.empty()) joined += ",";
        joined += p;
    }
    q->context_binary = joined;
    q->htp_perf_mode = false;
}

}  // namespace

void ApplyQnnModelConfig(SttModelKind kind, const SttQnnPaths& qnn,
                         sherpa_onnx::cxx::OfflineModelConfig* config) {
    sherpa_onnx::cxx::QnnConfig* q = FamilyQnnConfig(kind, config);
    if (qnn.Empty() || q == nullptr) return;
    Fill(q, SttQnnRoles(kind), qnn);
    if (kind == SttModelKind::kNemoTransducer) config->model_type = "nemo_transducer";
}

void ApplyQnnModelConfig(OnlineSttModelKind kind, const SttQnnPaths& qnn,
                         sherpa_onnx::cxx::OnlineModelConfig* config) {
    sherpa_onnx::cxx::QnnConfig* q = FamilyQnnConfig(kind, config);
    if (qnn.Empty() || q == nullptr) return;
    Fill(q, OnlineSttQnnRoles(kind), qnn);
    if (kind == OnlineSttModelKind::kNemoTransducer) config->model_type = "nemo_transducer";
}

sherpa_onnx::ModelFacts SttQnnModelFacts(const std::vector<SttQnnRole>& roles, const SttQnnPaths& qnn) {
    sherpa_onnx::ModelFacts facts;
    if (qnn.Empty()) return facts;
    facts.required_provider = "qnn";
    const std::vector<std::string> binaries = SttQnnContextBinaries(roles, qnn);
    auto cache = std::make_shared<std::optional<sherpa_onnx::QnnTargetFacts>>();
    facts.qnn_target = [binaries, cache]() {
        if (!*cache) {
            const model_detect::QnnBinariesTarget t = model_detect::ReadQnnBinariesTarget(binaries);
            sherpa_onnx::QnnTargetFacts f;
            f.status = t.status;
            f.detail = t.detail;
            if (t.socModelId) {
                f.soc_id = *t.socModelId;
                if (const sherpa_onnx::QnnSoc* soc = sherpa_onnx::FindQnnSocById(*t.socModelId)) f.soc = soc->name;
            }
            *cache = f;
        }
        return **cache;
    };
    return facts;
}

void SetQnnHtpPerfMode(SttModelKind kind, bool on, sherpa_onnx::cxx::OfflineModelConfig* config) {
    if (sherpa_onnx::cxx::QnnConfig* q = FamilyQnnConfig(kind, config)) q->htp_perf_mode = on;
}

void SetQnnHtpPerfMode(OnlineSttModelKind kind, bool on, sherpa_onnx::cxx::OnlineModelConfig* config) {
    if (sherpa_onnx::cxx::QnnConfig* q = FamilyQnnConfig(kind, config)) q->htp_perf_mode = on;
}

}  // namespace sherpaonnx
