// A stand-in for libQnnHtp.so: exports QnnInterface_getProviders with an interface table that
// fails at the stage named by the environment variable QNN_STUB_MODE (none, no_providers,
// old_api, backend, device, no_functions). Counters tell a test that everything was freed.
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

void qnn_stub_counters(int* out /* 4 ints */) {
  out[0] = g_backend_created;
  out[1] = g_backend_freed;
  out[2] = g_device_created;
  out[3] = g_device_freed;
}

}  // extern "C"
