#include "sherpa-onnx-qnn-binary-info.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <map>
#include <mutex>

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

QnnBinaryInfo ReadQnnBinaryInfo(const std::string& path) {
    QnnBinaryInfo out;
    std::lock_guard<std::mutex> lock(g_mutex);
    void* lib = Load(g_library);
    if (!lib) return out;  // library_missing
    auto get_providers = reinterpret_cast<GetProvidersFn>(dlsym(lib, "QnnSystemInterface_getProviders"));
    if (!get_providers) {
        out.status = "symbol_missing";
        return out;
    }
    const SystemProvider** providers = nullptr;
    uint32_t count = 0;
    if (get_providers(&providers, &count) != 0 || providers == nullptr || count == 0) {
        out.status = "no_provider";
        return out;
    }
    const SystemProvider* provider = nullptr;
    for (uint32_t i = 0; i < count; ++i) {
        const SystemProvider* c = providers[i];
        if (c && c->systemApiVersion.major == 1 && c->impl.create && c->impl.getBinaryInfo && c->impl.free) {
            provider = c;
            break;
        }
    }
    if (!provider) {
        out.status = "no_provider";
        return out;
    }

    // Read-only view of the file; MAP_PRIVATE so that nothing can ever reach the file.
    const int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        out.status = "unreadable_file";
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
        return out;
    }

    void* handle = nullptr;
    if (provider->impl.create(&handle) != 0 || handle == nullptr) {
        out.status = "info_failed";
        return out;
    }
    const void* info_raw = nullptr;
    uint64_t info_size = 0;
    const ErrorHandle err = provider->impl.getBinaryInfo(handle, map.addr, map.size, &info_raw, &info_size);
    if (err != 0 || info_raw == nullptr) {
        out.status = "info_failed";
    } else {
        const BinaryInfo* info = static_cast<const BinaryInfo*>(info_raw);
        if (info->version == kBinaryInfoVersion3) {
            out.status = "ok";
            out.socModelId = info->v3.socModel;  // copied before the handle is freed
        } else {
            out.status = "soc_not_in_binary_info";
        }
    }
    provider->impl.free(handle);
    return out;
}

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
}  // namespace
#endif
