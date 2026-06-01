#ifndef LMK_LANDMARK_UDP_H
#define LMK_LANDMARK_UDP_H

/*
 * landmark_udp.h — High-level UDP networking API for the Landmark runtime.
 *
 * These wrappers collapse libuv UDP callback boilerplate into awaitable,
 * scheduler-friendly operations that return lmk_UvRequest*.
 *
 * Key goals:
 *   - Bind/connect/send/receive with minimal user code.
 *   - Keep datagram buffers arena-backed and lifetime-safe.
 *   - Integrate naturally with task suspension/resume flow.
 *
 * Parallel with raw libuv:
 *   lmk_udp_new                ≈ uv_udp_init
 *   lmk_udp_bind               ≈ uv_udp_bind
 *   lmk_udp_connect            ≈ uv_udp_connect
 *   lmk_udp_send_async         ≈ uv_udp_send
 *   lmk_udp_recv_async         ≈ uv_udp_recv_start (single-shot)
 *   lmk_udp_recv_alloc_async   ≈ alloc_cb + recv_cb + task wake-up
 */

#include <lmk/const.h>

lmk_UvUdp* lmk_udp_new(lmk_Lifetime* lifetime,
                       lmk_Thread* thread,
                       lmk_Context ctx);

int lmk_udp_bind(lmk_UvUdp* udp,
                 const char* ip,
                 int port,
                 unsigned int flags);

int lmk_udp_connect(lmk_UvUdp* udp,
                    const char* ip,
                    int port);

lmk_UvRequest* lmk_udp_send_async(lmk_Lifetime* lifetime,
                                  lmk_Thread* thread,
                                  lmk_Context ctx,
                                  lmk_Task* task,
                                  lmk_UvUdp* udp,
                                  lmk_IoBuffer* buffer,
                                  const char* ip,
                                  int port);
lmk_UvRequest* lmk_udp_send(lmk_TaskScope scope,
                            lmk_UvUdp* udp,
                            lmk_IoBuffer* buffer,
                            const char* ip,
                            int port);

lmk_UvRequest* lmk_udp_send_to_async(lmk_Lifetime* lifetime,
                                     lmk_Thread* thread,
                                     lmk_Context ctx,
                                     lmk_Task* task,
                                     lmk_UvUdp* udp,
                                     lmk_IoBuffer* buffer,
                                     const struct sockaddr* address);
lmk_UvRequest* lmk_udp_send_to(lmk_TaskScope scope,
                               lmk_UvUdp* udp,
                               lmk_IoBuffer* buffer,
                               const struct sockaddr* address);

lmk_UvRequest* lmk_udp_recv_async(lmk_Lifetime* lifetime,
                                  lmk_Thread* thread,
                                  lmk_Context ctx,
                                  lmk_Task* task,
                                  lmk_UvUdp* udp,
                                  lmk_IoBuffer* buffer,
                                  unsigned int flags);
lmk_UvRequest* lmk_udp_recv(lmk_TaskScope scope,
                            lmk_UvUdp* udp,
                            lmk_IoBuffer* buffer,
                            unsigned int flags);

/*
 * Allocate a datagram buffer from ctx.localLifetime (mandatory) and issue
 * a single-shot receive request.  This keeps each receive buffer tied to the
 * currently executing task's local arena segment.
 */
lmk_UvRequest* lmk_udp_recv_alloc_async(lmk_Thread* thread,
                                        lmk_Context ctx,
                                        lmk_Task* task,
                                        lmk_UvUdp* udp,
                                        size_t capacity,
                                        unsigned int flags,
                                        lmk_IoBuffer** outBuffer);

int lmk_udp_request_source_ip(const lmk_UvRequest* request,
                              char* outBuf,
                              size_t outLen);

int lmk_udp_request_source_port(const lmk_UvRequest* request,
                                int* outPort);

int lmk_udp_close(lmk_UvUdp* udp);

#endif /* LMK_LANDMARK_UDP_H */
