/* One libuv process per Landmark task. The producer remains parked until
 * the exit callback has reaped the child and all initialized handles have
 * closed, even after a failed spawn, an output limit or cancellation. */
#include "result.h"
#include <limits.h>
#include <signal.h>
#include <string.h>

enum { BLOCK_SIZE = 16384, CAPTURE_LIMIT = 8 * 1024 * 1024 };

struct lm_ProcessOutput {
  int64_t code, signal;
  lmk_String out, err;
};

typedef struct Block {
  struct Block *next;
  size_t used;
  char bytes[BLOCK_SIZE];
} Block;

typedef struct {
  Block *first, *last;
  size_t length;
} Stream;

typedef struct {
  lmk_Task *task;
  lmk_Lifetime *scratch;
  uv_process_t child;
  uv_pipe_t pipes[3];
  uv_write_t write;
  Stream out, err;
  int status, signal, opened, pending;
  int64_t code;
  bool running;
} Process;

/* Snapshot the argv vector before enqueueing. The process and stream
 * buffers live only in scratch while the producer is executing. */
typedef struct {
  char **argv;
  lmk_String input;
  Process *active;
  int invalid;
} Command;

static void closed(uv_handle_t *handle) {
  Process *p = handle->data;
  if (--p->pending == 0)
    lmk_runtime_enqueue(p->task->runtime, p->task);
}

static void close_handle(uv_handle_t *handle) {
  if (!uv_is_closing(handle))
    uv_close(handle, closed);
}

/* Stop the direct child. Its handle stays open for the exit callback.
 * Close our pipe ends even when a descendant inherited the other ends. */
static void stop(Process *p, int error) {
  if (!p->status)
    p->status = error;
  for (int i = 0; i < p->opened; ++i)
    close_handle((uv_handle_t *)&p->pipes[i]);
  if (p->running)
    (void)uv_process_kill(&p->child, SIGKILL);
}

static void cancel_process(void *capture) {
  Command *cmd = capture;
  stop(cmd->active, UV_ECANCELED);
}

static void exited(uv_process_t *handle, int64_t code, int signal) {
  Process *p = handle->data;
  p->running = false;
  p->code = code;
  p->signal = signal;
  close_handle((uv_handle_t *)handle);
}

/* Deliver EOF after the final write. A child is free to exit without
 * consuming stdin. Its exit code and diagnostic streams are still useful. */
static void written(uv_write_t *request, int status) {
  Process *p = request->data;
  close_handle((uv_handle_t *)&p->pipes[0]);
  if (status < 0 && status != UV_EPIPE && status != UV_ECANCELED &&
      status != UV_ECONNRESET)
    stop(p, status);
}

static Stream *stream_for(Process *p, uv_handle_t *handle) {
  return handle == (uv_handle_t *)&p->pipes[1] ? &p->out : &p->err;
}

/* Append into fixed-size arena blocks. Reuse a partial tail after short
 * reads so a child writing one byte at a time cannot amplify storage. */
static void allocate(uv_handle_t *handle, size_t suggested, uv_buf_t *buf) {
  (void)suggested;
  Process *p = handle->data;
  Stream *s = stream_for(p, handle);
  if (!s->last || s->last->used == BLOCK_SIZE) {
    Block *block = lmk_chunk_alloc(p->scratch, sizeof(*block), 0);
    block->used = 0;
    block->next = NULL;
    if (s->last)
      s->last->next = block;
    else
      s->first = block;
    s->last = block;
  }
  *buf = uv_buf_init(s->last->bytes + s->last->used,
                     (unsigned int)(BLOCK_SIZE - s->last->used));
}

static void received(uv_stream_t *stream, ssize_t n, const uv_buf_t *buf) {
  (void)buf;
  Process *p = stream->data;
  Stream *s = stream_for(p, (uv_handle_t *)stream);
  if (n == UV_EOF)
    close_handle((uv_handle_t *)stream);
  else if (n < 0)
    stop(p, (int)n);
  else if ((size_t)n > CAPTURE_LIMIT - s->length)
    stop(p, UV_ENOBUFS);
  else {
    s->last->used += (size_t)n;
    s->length += (size_t)n;
  }
}

/* Copy only the final bytes into the task's result arena. */
static lmk_String collect(Stream *s) {
  uint8_t *bytes =
      lmk_chunk_alloc(lm_destination(), s->length + 1, lmk_TypeByte);
  size_t pos = 0;
  for (Block *block = s->first; block; block = block->next) {
    memcpy(bytes + pos, block->bytes, block->used);
    pos += block->used;
  }
  bytes[pos] = 0;
  return (lmk_String){pos + 1, pos, bytes};
}

static int start(Process *p, Command *cmd) {
  uv_loop_t *loop = p->task->runtime->loop;
  uv_stdio_container_t io[3] = {0};
  for (int i = 0; i < 3; ++i) {
    int status = uv_pipe_init(loop, &p->pipes[i], 0);
    if (status)
      return status;
    ++p->opened;
    ++p->pending;
    p->pipes[i].data = p;
    io[i].flags =
        UV_CREATE_PIPE | (i == 0 ? UV_READABLE_PIPE : UV_WRITABLE_PIPE);
    io[i].data.stream = (uv_stream_t *)&p->pipes[i];
  }
  uv_process_options_t options = {.file = cmd->argv[0],
                                  .args = cmd->argv,
                                  .exit_cb = exited,
                                  .stdio_count = 3,
                                  .stdio = io};
  lm_environment_lock();
  int status = uv_spawn(loop, &p->child, &options);
  lm_environment_unlock();
  /* libuv may have initialized the process handle even on ENOENT. */
  if (p->child.type == UV_PROCESS) {
    p->child.data = p;
    ++p->pending;
    // A late pipe setup error can follow a successful OS spawn. Keep
    // an active process until the exit callback, including on this path.
    p->running = uv_is_active((uv_handle_t *)&p->child);
    if (status && !p->running)
      close_handle((uv_handle_t *)&p->child);
  }
  if (status)
    return status;
  for (int i = 1; i < 3; ++i) {
    status = uv_read_start(io[i].data.stream, allocate, received);
    if (status)
      return status;
  }
  if (!cmd->input.length) {
    close_handle((uv_handle_t *)&p->pipes[0]);
    return 0;
  }
  uv_buf_t input =
      uv_buf_init((char *)cmd->input.data, (unsigned int)cmd->input.length);
  p->write.data = p;
  status = uv_write(&p->write, io[0].data.stream, &input, 1, written);
  if (status == UV_EPIPE || status == UV_ECONNRESET) {
    close_handle((uv_handle_t *)&p->pipes[0]);
    return 0;
  }
  return status;
}

static void execute(void *capture, void *storage) {
  Command *cmd = capture;
  lmk_Task *task = lmk_task_current();
  lmk_Lifetime *scratch = lmk_lifetime_new(task->runtime->owner);
  Process *p = lmk_chunk_alloc(scratch, sizeof(*p), 0);
  *p = (Process){.task = task, .scratch = scratch};
  int status = cmd->invalid ? cmd->invalid : start(p, cmd);
  if (status)
    stop(p, status);
  if (p->pending) {
    cmd->active = p;
    task->landmarkHandle->cancelWork = cancel_process;
    lmk_task_park();
    task->landmarkHandle->cancelWork = NULL;
    cmd->active = NULL;
  }
  if (!lm_task_should_cancel()) {
    if (p->status) {
      lmk_task_raise_error(task, __static, uv_err_name(p->status),
                           "Child process", uv_strerror(p->status));
    } else {
      lm_ProcessOutput *result = lm_new_block(sizeof(*result));
      *result = (lm_ProcessOutput){p->code, p->signal, collect(&p->out),
                                   collect(&p->err)};
      *(lm_ProcessOutput **)storage = result;
    }
  }
  lmk_lifetime_retire(scratch);
}

/* C arguments cannot carry embedded zeroes. Stream data is binary and
 * uses explicit lengths. The executable is always argv[0]. */
static Command *command(lmk_String program, lmk_Array args, lmk_String input) {
  Command *cmd = lm_new_block(sizeof(*cmd));
  *cmd = (Command){.input = input};
  if (!program.length || (args.length && args.width != sizeof(lmk_String)))
    cmd->invalid = UV_EINVAL;
  else if (args.length > INT_MAX - 2 || input.length > INT_MAX ||
           args.length > SIZE_MAX / sizeof(char *) - 2)
    cmd->invalid = UV_E2BIG;
  else {
    cmd->argv = lm_new_block(sizeof(char *) * (args.length + 2));
    for (size_t i = 0; i <= args.length; ++i) {
      lmk_String arg = i ? ((lmk_String *)args.data)[i - 1] : program;
      if (arg.length && memchr(arg.data, 0, arg.length)) {
        cmd->invalid = UV_EINVAL;
        break;
      }
      cmd->argv[i] = (char *)lm_text((const char *)arg.data, arg.length).data;
    }
    cmd->argv[args.length + 1] = NULL;
  }
  lm_region_hold(lm_destination(), input.data);
  return cmd;
}

lm_Task *lm_process_run(lmk_String program, lmk_Array args, lmk_String input) {
  return lm_spawn(execute, command(program, args, input),
                  sizeof(lm_ProcessOutput *));
}

static lm_ProcessOutput *output(lm_ProcessOutput *const *self) {
  if (!self || !*self)
    lm_fail("Unassigned process output");
  return *self;
}

int64_t lm_process_code(lm_ProcessOutput *const *self) {
  return output(self)->code;
}
int64_t lm_process_signal(lm_ProcessOutput *const *self) {
  return output(self)->signal;
}
lmk_String lm_process_stdout(lm_ProcessOutput *const *self) {
  return output(self)->out;
}
lmk_String lm_process_stderr(lm_ProcessOutput *const *self) {
  return output(self)->err;
}

/* Streaming leaves flow control to the caller. A producer owns the process
 * handle through reaping, regardless of whether anyone awaits its result.
 * A fast exit can close the process before the producer's first timeslice. */
struct lm_Child {
  uv_process_t process;
  lm_IO *pipes[3];
  lm_Task *wait;
  lmk_Task *parked;
  lm_ProcessOutput status;
  bool running, closed;
};

static void child_closed(uv_handle_t *handle) {
  lm_Child *child = handle->data;
  child->closed = true;
  if (child->parked)
    lmk_runtime_enqueue(child->parked->runtime, child->parked);
}

static void child_exited(uv_process_t *handle, int64_t code, int signal) {
  lm_Child *child = handle->data;
  child->running = false;
  child->status.code = code;
  child->status.signal = signal;
  uv_close((uv_handle_t *)handle, child_closed);
}

/* A cancelled wait owns termination. Closing individual pipes never
 * cancels a different pipe or prevents observing the final exit status. */
static void stop_child(void *raw) {
  lm_Child *child = raw;
  for (int i = 0; i < 3; i++)
    lm_process_pipe_close(child->pipes[i]);
  if (child->running)
    (void)uv_process_kill(&child->process, SIGKILL);
}

static void reap_child(void *raw, void *storage) {
  lm_Child *child = raw;
  if (!child->closed) {
    child->parked = lmk_task_current();
    lmk_task_park();
    child->parked = NULL;
  }
  child->wait->cancelWork = NULL;
  if (!lm_task_should_cancel()) {
    lm_ProcessOutput *status = lm_new_block(sizeof(*status));
    *status = child->status;
    *(lm_ProcessOutput **)storage = status;
  }
}

lm_Child *lm_process_start(lmk_String program, lmk_Array args) {
  Command *cmd = command(program, args, (lmk_String){0});
  lm_Child *child = lm_new_block(sizeof(*child));
  *child = (lm_Child){0};
  int status = cmd->invalid;
  uv_stdio_container_t io[3] = {0};
  for (int i = 0; i < 3 && !status; i++) {
    io[i].flags =
        UV_CREATE_PIPE | (i == 0 ? UV_READABLE_PIPE : UV_WRITABLE_PIPE);
    child->pipes[i] = lm_process_pipe(&io[i].data.stream);
    if (!child->pipes[i])
      status = UV_EIO;
  }
  if (!status) {
    uv_process_options_t options = {.file = cmd->argv[0],
                                    .args = cmd->argv,
                                    .exit_cb = child_exited,
                                    .stdio_count = 3,
                                    .stdio = io};
    lm_environment_lock();
    status =
        uv_spawn(lmk_task_current()->runtime->loop, &child->process, &options);
    lm_environment_unlock();
    if (child->process.type == UV_PROCESS) {
      child->process.data = child;
      child->running = uv_is_active((uv_handle_t *)&child->process);
      // Even failed launches may require a close callback. Pin the
      // submission arena before returning or propagating any failure.
      child->wait = lm_spawn(reap_child, child, sizeof(lm_ProcessOutput *));
      child->wait->drainOnCancel = true;
      child->wait->cancelWork = stop_child;
      if (status && !child->running)
        uv_close((uv_handle_t *)&child->process, child_closed);
    }
  }
  if (status) {
    stop_child(child);
    const char *msg = uv_strerror(status), *code = uv_err_name(status);
    lm_raise(lm_text(msg, strlen(msg)), (lmk_String){0},
             lm_text(code, strlen(code)));
    return NULL;
  }
  return child;
}

static lm_Child *checked_child(lm_Child *const *self) {
  if (!self || !*self || (*self)->wait->owner != lmk_task_current()->runtime)
    lm_fail("Invalid child process or event loop");
  return *self;
}
lm_IO *lm_child_input(lm_Child *const *self) {
  return checked_child(self)->pipes[0];
}
lm_IO *lm_child_output(lm_Child *const *self) {
  return checked_child(self)->pipes[1];
}
lm_IO *lm_child_error(lm_Child *const *self) {
  return checked_child(self)->pipes[2];
}
lm_Task *lm_child_wait(lm_Child *const *self) {
  return checked_child(self)->wait;
}

/* A zero-initialized owning binding has no resources to release. */
void lm_child_close(lm_Child *const *self) {
  if (!self || !*self)
    return;
  lm_Child *child = checked_child(self);
  if (!lm_task_cancel(&child->wait))
    stop_child(child);
}

/* Do not signal a recycled PID after exit. The handle owns the direct child
 * through the exit callback, independently of how its streams are used. */
int64_t lm_child_pid(lm_Child *const *self) {
  return uv_process_get_pid(&checked_child(self)->process);
}
void lm_child_signal(lm_Child *const *self, int64_t number) {
  lm_Child *child = checked_child(self);
  if (number < 0 || number > INT_MAX) lm_uv_error(UV_EINVAL);
  else lm_uv_error(child->running ? uv_process_kill(&child->process, (int)number) : UV_ESRCH);
}
