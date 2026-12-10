// Declarations-only stand-in for the Hexagon SDK's incs/remote.h, for syntax-checking remote_hexagon_worker.cpp on a host
// without the SDK (check.sh). Only what the worker uses, with the SDK's names; the values do not matter to a syntax check.
// The real build (build.sh) uses the SDK's header.
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef uint64_t remote_handle64;
#define CDSP_DOMAIN_ID 3
enum remote_rpc_latency_flags { RPC_DISABLE_QOS, RPC_PM_QOS, RPC_ADAPTIVE_QOS, RPC_POLL_QOS };
struct remote_rpc_control_latency { uint32_t enable; uint32_t latency; };
struct remote_rpc_control_unsigned_module { int domain; int enable; };
enum handle_control_req_id { DSPRPC_CONTROL_LATENCY = 1 };
enum session_control_req_id { DSPRPC_CONTROL_UNSIGNED_MODULE = 4 };
int remote_handle64_control(remote_handle64 h, uint32_t req, void* data, uint32_t datalen);
int remote_session_control(uint32_t req, void* data, uint32_t datalen);
#ifdef __cplusplus
}
#endif
