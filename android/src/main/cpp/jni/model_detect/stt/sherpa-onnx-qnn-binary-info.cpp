#include "sherpa-onnx-qnn-binary-info.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstddef>
#include <map>
#include <mutex>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace sherpaonnx {
namespace model_detect {

namespace {

// ---- The part of the QNN System interface this file uses -------------------------------------
// Layouts of QnnSystemInterface_t (QnnSystemInterface.h) and QnnSystemContext_BinaryInfo_t
// (QnnSystemContext.h), identical in QAIRT 2.40.0 and 2.43.1. The headers are Qualcomm's and are
// not part of this repository; only the positions are repeated. With -DQNN_QAIRT_HEADERS and
// the QAIRT include directory the asserts at the end of this file check them.
struct Version {
    uint32_t major, minor, patch;
};
using ErrorHandle = uint64_t;  // Qnn_ErrorHandle_t, 0 is success
using CreateFn = ErrorHandle (*)(void** handle);
using GetBinaryInfoFn = ErrorHandle (*)(void* handle, void* buffer, uint64_t size, const void** info,
                                        uint64_t* info_size);
using FreeFn = ErrorHandle (*)(void* handle);

struct SystemImpl {
    CreateFn create;
    GetBinaryInfoFn getBinaryInfo;
    void* getMetaData;
    FreeFn free;
};
struct SystemProvider {  // QnnSystemInterface_t
    uint32_t backendId;
    const char* providerName;
    Version systemApiVersion;
    SystemImpl impl;
};
using GetProvidersFn = ErrorHandle (*)(const SystemProvider*** providers, uint32_t* count);

struct BinaryInfoV3 {  // QnnSystemContext_BinaryInfoV3_t
    uint32_t backendId;
    const char* buildId;
    Version coreApiVersion;
    Version backendApiVersion;
    const char* socVersion;
    Version contextBlobVersion;
    uint64_t contextBlobSize;
    uint32_t numContextTensors;
    void* contextTensors;
    uint32_t numGraphs;
    void* graphs;
    void* platformInfo;
    uint32_t contextMetadataSize;
    void* contextMetadata;
    uint32_t socModel;
};
struct BinaryInfo {  // QnnSystemContext_BinaryInfo_t (the union is V1, V2 or V3)
    uint32_t version;
    BinaryInfoV3 v3;
};
constexpr uint32_t kBinaryInfoVersion3 = 3;

// Qnn_SocModel_t (QnnTypes.h of QAIRT 2.43.1), the SoCs of the SDK's table.
struct SocName {
    uint32_t id;
    const char* name;
};
constexpr SocName kSocNames[] = {
    {30, "SM8350"}, {36, "SM8450"}, {39, "SA8295"}, {42, "SM8475"}, {43, "SM8550"},
    {52, "SA8255"}, {57, "SM8650"}, {69, "SM8750"}, {77, "QCS9100"}, {87, "SM8850"},
};

std::mutex g_mutex;
std::string g_library = "libQnnSystem.so";
std::map<std::string, void*> g_handles;  // never dlclosed

void* Load(const std::string& name) {
    auto it = g_handles.find(name);
    if (it != g_handles.end()) return it->second;
    void* h = dlopen(name.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (h) g_handles[name] = h;
    return h;
}

struct Mapping {
    void* addr = MAP_FAILED;
    size_t size = 0;
    ~Mapping() {
        if (addr != MAP_FAILED) munmap(addr, size);
    }
};

}  // namespace

const char* QnnSocModelName(uint32_t id) {
    for (const SocName& s : kSocNames) {
        if (s.id == id) return s.name;
    }
    return nullptr;
}

void SetQnnSystemLibraryForTesting(const std::string& name) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_library = name.empty() ? "libQnnSystem.so" : name;
}

namespace {

/** The interface of the System API, or nullptr with `status`/`detail` set. Caller holds g_mutex. */
const SystemProvider* ResolveProvider(QnnBinaryInfo* why) {
#if defined(__APPLE__) && TARGET_OS_IPHONE
    why->status = "platform";
    why->detail = "the QNN runtime is Android only";
    return nullptr;
#else
    void* lib = Load(g_library);
    if (!lib) {
        why->status = "library_missing";
        const char* e = dlerror();
        why->detail = e ? e : "dlopen failed";
        return nullptr;
    }
    auto get_providers = reinterpret_cast<GetProvidersFn>(dlsym(lib, "QnnSystemInterface_getProviders"));
    if (!get_providers) {
        why->status = "symbol_missing";
        why->detail = "no QnnSystemInterface_getProviders in " + g_library;
        return nullptr;
    }
    const SystemProvider** providers = nullptr;
    uint32_t count = 0;
    const ErrorHandle perr = get_providers(&providers, &count);
    if (perr != 0 || providers == nullptr || count == 0) {
        why->status = "no_provider";
        why->detail = "QnnSystemInterface_getProviders: error " + std::to_string(perr) + ", " + std::to_string(count) + " providers";
        return nullptr;
    }
    for (uint32_t i = 0; i < count; ++i) {
        const SystemProvider* c = providers[i];
        if (c && c->systemApiVersion.major == 1 && c->impl.create && c->impl.getBinaryInfo && c->impl.free) return c;
    }
    why->status = "no_provider";
    why->detail = "no system interface of major version 1";
    return nullptr;
#endif
}

QnnBinaryInfo ReadOne(const SystemProvider* provider, const std::string& path) {
    QnnBinaryInfo out;
    // A view of the file; MAP_PRIVATE so that nothing can ever reach the file (the API takes a
    // non-const buffer; pages are copied only if it writes).
    const int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        out.status = "unreadable_file";
        out.detail = "open failed";
        return out;
    }
    struct stat st;
    Mapping map;
    if (fstat(fd, &st) == 0 && st.st_size > 0) {
        map.size = static_cast<size_t>(st.st_size);
        map.addr = mmap(nullptr, map.size, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    }
    close(fd);
    if (map.addr == MAP_FAILED) {
        out.status = "unreadable_file";
        out.detail = "the file is empty or cannot be mapped";
        return out;
    }

    void* handle = nullptr;
    const ErrorHandle cerr = provider->impl.create(&handle);
    if (cerr != 0 || handle == nullptr) {
        out.status = "info_failed";
        out.detail = "QnnSystemContext_create: error " + std::to_string(cerr);
        return out;
    }
    const void* info_raw = nullptr;
    uint64_t info_size = 0;
    const ErrorHandle err = provider->impl.getBinaryInfo(handle, map.addr, map.size, &info_raw, &info_size);
    if (err != 0 || info_raw == nullptr) {
        out.status = "info_failed";
        out.detail = "QnnSystemContext_getBinaryInfo: error " + std::to_string(err);
    } else {
        const BinaryInfo* info = static_cast<const BinaryInfo*>(info_raw);
        // binaryInfoSize is the size of the binary's metadata, not of this struct (0 on 2.40), so
        // the version field alone tells the layout.
        if (info->version == kBinaryInfoVersion3) {
            out.status = "ok";
            out.socModelId = info->v3.socModel;  // copied before the handle is freed
        } else {
            out.status = "soc_not_in_binary_info";
            out.detail = "binary info version " + std::to_string(info->version) + ", size " + std::to_string(info_size);
        }
    }
    provider->impl.free(handle);
    return out;
}

}  // namespace

std::vector<QnnBinaryInfo> ReadQnnBinaryInfos(const std::vector<std::string>& paths) {
    std::lock_guard<std::mutex> lock(g_mutex);
    QnnBinaryInfo why;
    const SystemProvider* provider = paths.empty() ? nullptr : ResolveProvider(&why);
    std::vector<QnnBinaryInfo> out;
    out.reserve(paths.size());
    for (const std::string& p : paths) out.push_back(provider ? ReadOne(provider, p) : why);
    return out;
}

QnnBinaryInfo ReadQnnBinaryInfo(const std::string& path) { return ReadQnnBinaryInfos({path})[0]; }

}  // namespace model_detect
}  // namespace sherpaonnx

#ifdef QNN_QAIRT_HEADERS
#include <cstddef>

#include "QnnInterface.h"
#include "System/QnnSystemContext.h"
#include "System/QnnSystemInterface.h"
namespace {
using sherpaonnx::model_detect::BinaryInfo;
using sherpaonnx::model_detect::SystemImpl;
using sherpaonnx::model_detect::SystemProvider;
static_assert(sizeof(Qnn_Version_t) == 12, "Qnn_Version_t");
static_assert(offsetof(SystemProvider, providerName) == offsetof(QnnSystemInterface_t, providerName), "providerName");
static_assert(offsetof(SystemProvider, systemApiVersion) == offsetof(QnnSystemInterface_t, systemApiVersion), "version");
static_assert(offsetof(SystemProvider, impl) == offsetof(QnnSystemInterface_t, QNN_SYSTEM_INTERFACE_VER_NAME), "impl");
static_assert(offsetof(SystemImpl, getBinaryInfo) == offsetof(QNN_SYSTEM_INTERFACE_VER_TYPE, systemContextGetBinaryInfo), "getBinaryInfo");
static_assert(offsetof(SystemImpl, free) == offsetof(QNN_SYSTEM_INTERFACE_VER_TYPE, systemContextFree), "free");
static_assert(offsetof(BinaryInfo, v3) == offsetof(QnnSystemContext_BinaryInfo_t, contextBinaryInfoV3), "v3");
static_assert(offsetof(BinaryInfo, v3) + offsetof(sherpaonnx::model_detect::BinaryInfoV3, socModel) ==
                  offsetof(QnnSystemContext_BinaryInfo_t, contextBinaryInfoV3) +
                      offsetof(QnnSystemContext_BinaryInfoV3_t, socModel), "socModel");
static_assert(QNN_SYSTEM_CONTEXT_BINARY_INFO_VERSION_3 == 3, "version 3");
// The id map against Qnn_SocModel_t, entry by entry (the order of kSocNames).
static_assert(sherpaonnx::model_detect::kSocNames[0].id == QNN_SOC_MODEL_SM8350, "SM8350");
static_assert(sherpaonnx::model_detect::kSocNames[1].id == QNN_SOC_MODEL_SM8450, "SM8450");
static_assert(sherpaonnx::model_detect::kSocNames[2].id == QNN_SOC_MODEL_SA8295, "SA8295");
static_assert(sherpaonnx::model_detect::kSocNames[3].id == QNN_SOC_MODEL_SM8475, "SM8475");
static_assert(sherpaonnx::model_detect::kSocNames[4].id == QNN_SOC_MODEL_SM8550, "SM8550");
static_assert(sherpaonnx::model_detect::kSocNames[5].id == QNN_SOC_MODEL_SA8255, "SA8255");
static_assert(sherpaonnx::model_detect::kSocNames[6].id == QNN_SOC_MODEL_SM8650, "SM8650");
static_assert(sherpaonnx::model_detect::kSocNames[7].id == QNN_SOC_MODEL_SM8750, "SM8750");
static_assert(sherpaonnx::model_detect::kSocNames[8].id == QNN_SOC_MODEL_QCS9100, "QCS9100");
static_assert(sherpaonnx::model_detect::kSocNames[9].id == QNN_SOC_MODEL_SM8850, "SM8850");
}  // namespace
#endif
