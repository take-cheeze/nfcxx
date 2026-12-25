// The part of the Voyager SDK's axruntime/axruntime.h that plamo3_serve.cpp uses, declared for builds without the SDK
// (test/fake_card.cpp implements it).
#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct axrContext axrContext;
typedef struct axrConnection axrConnection;
typedef struct axrModel axrModel;
typedef struct axrModelInstance axrModelInstance;
typedef struct axrProperties axrProperties;
typedef struct axrObject axrObject;
#define AXR_OBJECT(o) ((axrObject *)(o))
typedef enum { AXR_SUCCESS = 0, AXR_ERROR_UNKNOWN = 1 } axrResult;
typedef struct { char name[256]; } axrDeviceInfo;
typedef struct {
  void *ptr;
  int fd;
  size_t offset;
  size_t size;
} axrArgument;
axrContext *axr_create_context(void);
void axr_destroy(axrObject *);
const char *axr_last_error_string(const axrObject *);
const char *axr_error_string(axrResult);
size_t axr_list_devices(axrContext *, axrDeviceInfo **);
axrConnection *axr_device_connect(axrContext *, const axrDeviceInfo *, size_t, axrProperties *);
axrModel *axr_load_model(axrContext *, const char *);
axrProperties *axr_create_properties(axrContext *, const char *);
axrModelInstance *axr_load_model_instance(axrConnection *, axrModel *, axrProperties *);
#ifdef __cplusplus
}
#endif
