#pragma once
#include <lmk/values.h>

/* Completion hooks run synchronously on the owning loop after cleanup.
 * Unlink before dispatch so callbacks may cancel other handles safely. */
typedef struct lm_Listener {
  struct lm_Listener *next;
  void (*notify)(lm_Task *, void *);
  void *context;
  lmk_Lifetime *owner;
} lm_Listener;

/*
 * A task control block is recycled as soon as its callback finishes. Keep
 * the result and its completer in the submission lifetime so a copied
 * Task[T] can be awaited after the original producer has left the pool.
 * Only the owner loop mutates these lists. There is no polling thread.
 */
struct lm_Task {
  lmk_Runtime *owner;
  lmk_Lifetime *region;
  lmk_Task *producer, *head, *tail;
  lm_OutcomePack pack;
  lmk_Completer completion;
  lm_TaskWork work;
  void *capture;
  size_t width;
  lm_TaskState state;
  bool manual;
  bool cancellationRequested;
  /* Intrusive list of active producers on an isolated event loop. */
  lm_Task *previousProducer, *nextProducer;
  lm_Task *source;
  lm_Listener *listeners;
  bool drainOnCancel;
  /* A native operation can own several events. Its cancellation hook
   * requests shutdown. Only the last close callback wakes its producer. */
  void (*cancelWork)(void *capture);
  void *worker;
  lm_Group *drainingGroup;
  lmk_LandmarkError *error;
};

/* Borrow a live libuv handle for the duration of a synchronous operation. */
uv_handle_t *lm_io_handle(lm_IO *const *self);
/* Create an unconnected, tracked pipe and lend it to uv_spawn. */
lm_IO *lm_process_pipe(uv_stream_t **stream);
void lm_process_pipe_close(lm_IO *io);

lm_Task *lm_prepare_task(lm_TaskWork work, void *capture, size_t width);
void lm_start_task(lm_Task *handle);
lm_Task *lm_source(lm_Task *handle);
lmk_LandmarkError *lm_make_failure(lmk_String message, lmk_String trace,
                                   lmk_String code);
