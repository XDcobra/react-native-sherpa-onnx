// A stand-in for libQnnHtp.so: exports QnnInterface_getProviders with an interface table that
// fails at the stage named by the environment variable QNN_STUB_MODE (none, no_providers,
// old_api, backend, device, no_functions). Counters tell a test that everything was freed.
// It also stands in for libQnnSystem.so: QnnSystemInterface_getProviders, with the mode in
// QNN_STUB_SYSTEM_MODE (none, no_providers, create_fails, info_fails, v2, zero_info_size). getBinaryInfo reports
// the first 4 bytes of the file (little endian) as the SoC model of a version 3 binary info.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

extern "C" {

struct ApiVersion { uint32_t v[6]; };
typedef uint64_t (*BackendCreateFn)(void*, const void**, void**);
typedef uint64_t (*BuildIdFn)(const char**);
typedef uint64_t (*FreeFn)(void*);
typedef uint64_t (*DeviceCreateFn)(void*, const void**, void**);

struct Table {
  void* p[44];
};
struct Provider {
  uint32_t backend_id;
  const char* name;
  ApiVersion api;
  Table t;
};

static int g_backend_created = 0, g_backend_freed = 0, g_device_created = 0, g_device_freed = 0;
static char g_token;

static uint64_t BackendCreate(void*, const void**, void** out) { ++g_backend_created; *out = &g_token; return 0; }
static uint64_t BackendFree(void*) { ++g_backend_freed; return 0; }
static uint64_t DeviceCreateOk(void*, const void**, void** out) { ++g_device_created; *out = &g_token; return 0; }
static uint64_t DeviceCreateFail(void*, const void**, void**) { return 1008; }
static uint64_t DeviceFree(void*) { ++g_device_freed; return 0; }
static uint64_t BuildId(const char** id) { *id = "v2.99.0.stub"; return 0; }
static uint64_t BackendCreateFail(void*, const void**, void**) { return 6003; }

static Provider g_provider;
static const Provider* g_list[1] = {&g_provider};

uint64_t QnnInterface_getProviders(const Provider*** providers, uint32_t* count) {
  const char* mode = getenv("QNN_STUB_MODE");
  if (!mode) mode = "none";
  memset(&g_provider, 0, sizeof(g_provider));
  g_provider.name = "stub";
  g_provider.api.v[0] = 2;
  g_provider.api.v[1] = strcmp(mode, "old_api") == 0 ? 8 : 32;
  if (strcmp(mode, "no_providers") == 0) {
    *providers = nullptr;
    *count = 0;
    return 0;
  }
  if (strcmp(mode, "no_functions") != 0) {
    g_provider.t.p[1] = reinterpret_cast<void*>(strcmp(mode, "backend") == 0 ? BackendCreateFail : BackendCreate);
    g_provider.t.p[4] = reinterpret_cast<void*>(BuildId);
    g_provider.t.p[8] = reinterpret_cast<void*>(BackendFree);
    g_provider.t.p[40] = reinterpret_cast<void*>(strcmp(mode, "device") == 0 ? DeviceCreateFail : DeviceCreateOk);
    g_provider.t.p[43] = reinterpret_cast<void*>(DeviceFree);
  }
  *providers = g_list;
  *count = 1;
  return 0;
}

// ---- QnnSystem ---------------------------------------------------------------------------
struct SysImpl {
  uint64_t (*create)(void**);
  uint64_t (*getBinaryInfo)(void*, void*, uint64_t, const void**, uint64_t*);
  void* getMetaData;
  uint64_t (*free_fn)(void*);
};
struct SysProvider {
  uint32_t backend_id;
  const char* name;
  uint32_t version[3];
  SysImpl impl;
};
struct BinaryInfoStub {  // version, then a V3 body whose socModel is the last u32
  uint32_t version;
  uint8_t body[200];
};
static int g_sys_created = 0, g_sys_freed = 0;
static BinaryInfoStub g_info;
static uint64_t SysCreate(void** h) {
  const char* mode = getenv("QNN_STUB_SYSTEM_MODE");
  if (mode && strcmp(mode, "create_fails") == 0) return 1;
  ++g_sys_created;
  *h = &g_token;
  return 0;
}
static uint64_t SysFree(void*) { ++g_sys_freed; return 0; }
static uint64_t SysGetBinaryInfo(void*, void* buf, uint64_t size, const void** info, uint64_t* info_size) {
  const char* mode = getenv("QNN_STUB_SYSTEM_MODE");
  if (mode && strcmp(mode, "info_fails") == 0) return 1;
  if (size < 4) return 1;
  uint32_t id;
  memcpy(&id, buf, 4);
  memset(&g_info, 0, sizeof(g_info));
  g_info.version = (mode && strcmp(mode, "v2") == 0) ? 2 : 3;
  // socModel is the last field of the V3 struct (offset 128 from the union start at 8 on LP64).
  memcpy(reinterpret_cast<uint8_t*>(&g_info) + 8 + 128, &id, 4);
  *info = &g_info;
  *info_size = (mode && strcmp(mode, "zero_info_size") == 0) ? 0 : sizeof(g_info);
  return 0;
}
static SysProvider g_sys_provider;
static const SysProvider* g_sys_list[1] = {&g_sys_provider};

uint64_t QnnSystemInterface_getProviders(const SysProvider*** providers, uint32_t* count) {
  const char* mode = getenv("QNN_STUB_SYSTEM_MODE");
  memset(&g_sys_provider, 0, sizeof(g_sys_provider));
  g_sys_provider.name = "stub-system";
  g_sys_provider.version[0] = 1;
  g_sys_provider.version[1] = 6;
  g_sys_provider.impl = {SysCreate, SysGetBinaryInfo, nullptr, SysFree};
  if (mode && strcmp(mode, "no_providers") == 0) {
    *providers = nullptr;
    *count = 0;
    return 0;
  }
  *providers = g_sys_list;
  *count = 1;
  return 0;
}

void qnn_stub_system_counters(int* out /* 2 ints */) {
  out[0] = g_sys_created;
  out[1] = g_sys_freed;
}

void qnn_stub_counters(int* out /* 4 ints */) {
  out[0] = g_backend_created;
  out[1] = g_backend_freed;
  out[2] = g_device_created;
  out[3] = g_device_freed;
}

}  // extern "C"
