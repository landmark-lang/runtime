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
  lm_Task *source;
  lm_Listener *listeners;
  bool drainOnCancel;
  void *worker;
  lm_Group *drainingGroup;
  lmk_LandmarkError *error;
};

lm_Task *lm_prepare_task(lm_TaskWork work, void *capture, size_t width);
void lm_start_task(lm_Task *handle);
lm_Task *lm_source(lm_Task *handle);
lmk_LandmarkError *lm_make_failure(lmk_String message, lmk_String trace,
                                   lmk_String code);
