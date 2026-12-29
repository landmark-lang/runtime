#ifndef __std_lmk_runtime
#define __std_lmk_runtime

#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 600
#endif

#include <stdint.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stddef.h>
#include <ucontext.h>
#include <uv.h>

#ifdef __APPLE__
// The Darwin signal headers can define a shorter ucontext_t if included
// before _XOPEN_SOURCE. This silently changes task and scheduler offsets
// across translation units. Require room for the embedded machine context.
_Static_assert(sizeof(ucontext_t) >= sizeof(*((ucontext_t *)0)->uc_mcontext),
               "Include Landmark runtime headers before Darwin signal headers");
#endif

#define LMK_OBJ_MAGIC0 (0xDE)
#define LMK_OBJ_MAGIC1 (0xAD)
#define LMK_OBJ_MAGIC2 (0xFEED)

#define LMK_IO_STDIN (0)
#define LMK_IO_STDOUT (1)
#define LMK_IO_STDERR (2)

#define LMK_ARENA_CAPACITY (12 * 1024)
#define LMK_CACHELINE_SIZE (64)

#if defined(__GNUC__) || defined(__clang__)
#define LMK_CACHE_ALIGNED __attribute__((aligned(LMK_CACHELINE_SIZE)))
#else
#define LMK_CACHE_ALIGNED
#endif

#define null (NULL)
#define undefined null
#define is_undefined(p) (p == null)
#define is_not_undefined(p) (p != null)
#include <stdbool.h>
#include <stdlib.h>
#define mut
#define Nullable
#define final
#define unsafe
#define public
#define exclusive

#if defined(__GNUC__) || defined(__clang__)
#define likely(x) __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)
#else
#define likely(x) (x)
#define unlikely(x) (x)
#endif

// Define all the structs ahead of time.
struct __lmk_Chunk;
struct __lmk_TypeInfo;
struct __lmk_Lifetime;
struct __lmk_Arena;
struct __lmk_Thread;
struct __lmk_Task;
struct __lmk_Context;
struct __lmk_Runtime;
struct __lmk_Completer;
struct __lmk_FrameCapture;
struct __lmk_String;
struct __lmk_LandmarkError;
struct __lmk_LandmarkTTYStream;
struct __lmk_Environment;
struct __lmk_IoBuffer;
struct __lmk_UvRequest;
struct __lmk_UvHandleBase;
struct __lmk_UvTcp;
struct __lmk_UvUdp;
struct __lmk_UvPipe;
struct __lmk_UvTty;
struct __lmk_UvTimer;
struct __lmk_UvSignal;
struct __lmk_UvFsEvent;
struct __lmk_UvFsPoll;
struct __lmk_ReflectProperty;
struct __lmk_ReflectMethod;

typedef enum {
    lmk_TypeUnsafeAny = 0,
    lmk_TypeLifetime,
    lmk_TypeEnvironment,
    lmk_TypeThread,
    lmk_TypeRunnable,
    lmk_TypeStream,
    lmk_TypeArena,
    lmk_TypeAny,
    lmk_TypeByte,
    lmk_TypeString,
} LmkTypeCodes;

typedef enum {
    /**
     * The task is running so there is not a single need to schedule it.
     */
    lmk_TaskRunning,

    /**
     * The task is blocked so it should not be scheduled.
     */
    lmk_TaskBlocked,

    /**
     * The task is completed so it can be scheduled.
     */
    lmk_TaskCompleted,
} lmk_TaskStatus;

typedef enum {
    lmk_LifetimeStatic = 0,
    lmk_LifetimeLocal = 1,
    lmk_LifetimeObject = 2,
} lmk_LifetimeClass;

typedef enum {
    lmk_CompleterPending = 0,
    lmk_CompleterRunning,
    lmk_CompleterYielded,
    lmk_CompleterReady,
    lmk_CompleterCompleted,
    lmk_CompleterCancelled,
} lmk_CompleterState;

typedef enum {
    lmk_ThreadStandard = 0,
} lmk_ThreadKind;

typedef enum {
    lmk_UvRequestNone = 0,
    lmk_UvRequestConnect,
    lmk_UvRequestWrite,
    lmk_UvRequestShutdown,
    lmk_UvRequestStreamRead,
    lmk_UvRequestStreamAccept,
    lmk_UvRequestUdpSend,
    lmk_UvRequestUdpRecv,
    lmk_UvRequestFs,
    lmk_UvRequestTimer,
    lmk_UvRequestSignal,
    lmk_UvRequestFsEvent,
    lmk_UvRequestFsPoll,
    lmk_UvRequestGetAddrInfo,
    lmk_UvRequestTick,
    lmk_UvRequestGetNameInfo,
} lmk_UvRequestKind;

/**
 * @since 0.0.1
 *
 * The data type used to represent destructor functions in Landmark.
 */
typedef void (*lmk_destructor)(void*);

/**
 * Something used to describe any task handle in Landmark. This is easy because libUV did it for us.
 */
typedef uv_handle_t lmk_TaskHandle;

/**
 * @since 0.0.1
 *
 * The data type of functions that allow us to allocate memory inside of a Lifetime. All memory allocated in the content of this lifetime would be handled
 * using this allocator. This would kind of represent any third party allocators that users can define and use themselves.
 */
typedef void* (*lmk_allocator)(struct __lmk_Lifetime* lifetime, size_t size, struct __lmk_TypeInfo* type);

/**
 * The entry point for any given thread. A thread MUST use this pattern and convention.
 */
typedef void (*lmk_ThreadEntryPoint)(void* env);

/**
 * The callback associated with a task when it is at a given status. This is called every now and then,
 */
typedef void (*lmk_TaskCallback)(struct __lmk_Task* task, void* data);
typedef void (*lmk_TaskCatchCallback)(struct __lmk_Task* task, struct __lmk_LandmarkError* error, void* userData);
typedef void* (*lmk_ExecutionFrame)(void* receiver, struct __lmk_Context parent, va_list args);
typedef void* (*lmk_ExecutionFrameUnified)(void* optional_receiver, struct __lmk_Context parent_context, ...);
typedef void* (*lmk_OffloadWorkUnified)(void* optional_receiver, struct __lmk_Context parent_context, ...);
typedef void (*lmk_OffloadComplete)(struct __lmk_Task* task, void* result);
typedef uint8_t (*lmk_CompleterPoll)(struct __lmk_Completer* completer, struct __lmk_Task* task);

/**
 * @brief This is used in constructors to kind of bind something to the 'self' pointer in the case that the
 * 'self' pointer is not something already defined in a previous constructor.
 */
#define $initInstance(type, code)                            \
    if (is_undefined(self)) {                                \
        self = lmk_chunk_alloc(__local, sizeof(type), code); \
    }

typedef struct __lmk_String {
    /**
     * The capacity of this string. Essentially, how much this string can hold in total.
     */
    size_t capacity;

    /**
     * The length of this string. Which is basically, how much this string currently holds.
     */
    size_t length;

    /**
     * The chunk of memory where we keep all of the data inside of this string.
     */
    uint8_t* data;
} lmk_String;

typedef struct __lmk_LandmarkError {
    lmk_String code;
    lmk_String reason;
    lmk_String message;
} lmk_LandmarkError;

/**
 * @since 0.0.2
 * @brief A single Java-style runtime annotation attached to a type, struct property, or function.
 *
 * Annotations are statically allocated (e.g. as compile-time constants) and therefore carry
 * const pointers.  The reflection engine never owns or copies annotation data — it only references it.
 */
typedef struct __lmk_Annotation {
    /**
     * The annotation name, e.g. "Nullable", "Deprecated", "SerializedName".
     * Not NUL-terminated by convention; use nameLen for safe access.
     */
    const char* name;
    size_t nameLen;

    /**
     * Optional annotation value string, e.g. the new-name argument for "@Deprecated(replacement)".
     * NULL when the annotation carries no value.  Not NUL-terminated; use valueLen.
     */
    const char* value;
    size_t valueLen;
} lmk_Annotation;

/**
 * @since 0.0.3
 * @brief Reflection metadata for a single struct field/property.
 */
typedef struct __lmk_ReflectProperty {
    const char* name;
    size_t nameLen;
    const char* typeName;
    size_t typeNameLen;
    size_t offset;
    size_t size;
    const lmk_Annotation* annotations;
    size_t annotationCount;
} lmk_ReflectProperty;

/**
 * @since 0.0.3
 * @brief Reflection metadata for a single callable method.
 */
typedef struct __lmk_ReflectMethod {
    const char* name;
    size_t nameLen;
    lmk_ExecutionFrameUnified frame;
    const lmk_Annotation* annotations;
    size_t annotationCount;
} lmk_ReflectMethod;

typedef struct __lmk_TypeInfo {
    /**
     * The name of this type.
     */
    lmk_String* name;

    /**
     * The code that can be used for fast type checking.
     */
    size_t id;

    /**
     * The expected size of every instance of this type.
     */
    size_t size;

    /**
     * @since 0.0.2
     * Pointer to a statically-allocated array of annotations applied to this type.
     * NULL when there are no annotations.  The reflection engine never frees this pointer.
     */
    const lmk_Annotation* annotations;

    /**
     * @since 0.0.2
     * Number of entries in the annotations array.
     */
    size_t annotationCount;

    /**
     * @since 0.0.3
     * Reflection property metadata emitted by the compiler/runtime.
     */
    const lmk_ReflectProperty* properties;
    size_t propertyCount;

    /**
     * @since 0.0.3
     * Reflection method metadata emitted by the compiler/runtime.
     */
    const lmk_ReflectMethod* methods;
    size_t methodCount;
} lmk_Type;

/**
 * @since 0.0.1
 * @brief The runtime representation of all the types inside a Landmark project.
 */
typedef struct __lmk_TypeTable {
    size_t length;
    size_t capacity;
    lmk_Type* types;
} lmk_TypeTable;

/**
 * A Landmark Arena. Basically used for arena allocations to kind of ensure that we are pooling memory into logical blocks, here and there.
 * This should never be used directly because this is neither attached to any lifetimes so it does not get cleaned up automatically ever.
 */
typedef struct __lmk_Arena {
    /**
     * To the next region of memory.
     */
    struct __lmk_Arena* next;

    /**
     * To the last region of memory we have here.
     */
    struct __lmk_Arena* last;

    /**
     * The total amount of memory this arena can hold.
     */
    size_t capacity;

    /**
     * How much memory the arena has allocated.
     */
    size_t size;

    /**
     * Backing memory is materialized on the first allocation in this segment.
     */
    uint8_t* data;
    /* Standalone native arenas have no owner and are never indexed. */
    struct __lmk_Lifetime *owner;
    /* Intrusive links for the owning thread's address index. firstRange
     * starts this segment's sorted slice of the lifetime's allocation log. */
    struct __lmk_Arena *branch[2];
    int height;
    size_t firstRange;
} lmk_Arena;

/**
 * One of the more opaque and lower level types in the Landmark runtime. You would only see this when you are working with creating a memory allocator.
 * It is what the implementation agnostic memory allocation function ACTUALLY works with. It is also the foundation behind runtime reflection in Landmark
 * and how we would get (or at leas try to get) a lot of reusability in C.
 *
 * The user-data region immediately follows this header in memory; use lmk_chunk_data(chunk) to obtain its address rather than storing a
 * redundant pointer inside the header itself.
 */
typedef struct LMK_CACHE_ALIGNED __lmk_Chunk {
    /**
     * First magic byte. This is the first of the bytes used to validate if a given chunk of memory is actually allocated by the Landmark
     * runtime. I mean, if it isn't, we do not want anybody to be able to free it, right?
     */
    uint8_t $magic0;

    /**
     * Second magic byte.
     */
    uint8_t $magic1;

    /**
     * The third and last entry that is used to confirm whether or not memory was allocated by Landmark. Which is fair.
     */
    uint16_t $magic2;

    /**
     * This is how we set the lifetime that this chunk of memory was allocated in.
     */
    struct __lmk_Lifetime* lifetime;

    /**
     * The type code of this object. It would direct to a lmk_TypeTable entry so we would be able to obtain the type information of this chunk of memory even after it
     * has been allocated at runtime.
     */
    size_t $type;

    /**
     * The size of this chunk of memory. Well, this might prove to be useful so I left it in here.
     */
    size_t $size;

    /**
     * The chunk of memory forward of this one in memory.
     */
    struct __lmk_Chunk* next;

    /**
     * The chunk of memory backward of this one in memory.
     */
    struct __lmk_Chunk* previous;

    /**
     * The destructor function that should be called when this gets deallocated. Only used when a class in Landmark overrides the Droppable
     * base. Which has that onDestroy function.
     */
    lmk_destructor deallocator;
    lmk_destructor valueDrop; /* delete, move or final arena release */
    unsigned refLocks;
    bool ownedRef;
    bool invalidated; /* deleted Ref storage remains reserved until arena release */
    bool readOnly;
} lmk_Chunk;

_Static_assert(offsetof(lmk_Chunk, lifetime) % _Alignof(void*) == 0,
               "lmk_Chunk lifetime field must remain pointer-aligned.");
_Static_assert(_Alignof(lmk_Chunk) >= _Alignof(max_align_t),
               "lmk_Chunk alignment must satisfy the runtime allocation contract.");
_Static_assert(sizeof(lmk_Chunk) % _Alignof(max_align_t) == 0,
               "lmk_Chunk header size must preserve user-data alignment.");

inline static size_t lmk_chunk_allocation_span(size_t payloadSize) {
    const size_t alignment = _Alignof(lmk_Chunk);
    if (payloadSize > SIZE_MAX - sizeof(lmk_Chunk) - (alignment - 1)) abort();
    return (sizeof(lmk_Chunk) + payloadSize + (alignment - 1)) & ~(alignment - 1);
}

/**
 * A structure used to internally represent a lifetime. None of the fields get exposed to the Landmark environment so this is fair game. Inside
 * of Landmark, the Lifetime type is very opaque.
 */
typedef struct __lmk_Lifetime {
    /* Automatic Landmark lifetimes share a release group only when
     * dependencies would otherwise form a cycle. */
    /* Foreign loops must never traverse a mutating allocation ledger. */
    uv_thread_t ledgerOwner;
    struct lm_Region *region;
    struct __lmk_Lifetime *regionNext;
    struct lm_Frame *declarationFrame; /* set only while a named owner is in scope */
    /**
     * The first item that was allocated in this lifetime.
     */
    lmk_Chunk* head;

    /**
     * The last item that has been allocated in this lifetime.
     */
    lmk_Chunk* tail;

    /**
     * How many chunks of memory have been allocated so far inside of this lifetime.
     */
    size_t length;

    /**
     * How much memory has been allocated so far inside of this lifetime.
     */
    size_t size;

    /**
     * The arena allocator that handles allocating memory for this lifetime.
     */
    lmk_Arena* arena;

    /**
     * The next lifetime in this list of pointers. This property anr previous ONLY matter in scenarios where lifetimes are grouped together. A kind of
     * "optimization" that must be made when a user creates his or her own lifetime.
     */
    struct __lmk_Lifetime* next;

    /**
     * The last lifetime in the same group with this one.
     */
    struct __lmk_Lifetime* last;
    /* Only the owning event loop retires asynchronous scratch storage. */
    bool retired;

    /**
     * The lifetime that owns the group inside which we find this one.
     */
    struct __lmk_Lifetime* group;

    /**
     * The thread this lifetime comes from. This is kind of like a utility field we use to retrieve the context of a function since all
     * Landmark functions have a __local lifetime. We can just take advantage of that trait to add support for the desired behavior.
     */
    struct __lmk_Thread* thread;

    /**
     * Lifetime classification used to enforce async memory safety semantics.
     */
    lmk_LifetimeClass klass;

    /**
     * Parent lifetime in the ownership tree.
     */
    struct __lmk_Lifetime* parent;

    /**
     * Number of async users currently pinning this lifetime.
     */
    atomic_size_t pinCount;

    /**
     * Whether this lifetime is still valid for allocations/references.
     */
    atomic_uchar alive;

    /**
     * Per-lifetime chunk range ledger for fast hierarchical pointer validation.
     *
     * Payload intervals append in allocation order and are sorted within
     * each segment. Removed chunks keep an empty interval. rangeCount counts
     * log entries, while length counts live chunks. Both arrays live outside
     * the storage they validate.
     */
    uintptr_t* rangeStarts;
    uintptr_t* rangeEnds;
    size_t rangeCount;
    size_t rangeCapacity;
} lmk_Lifetime;

/**
 * A structure that represents the given context of Landmark code a thread was running in. It is nice to note that
 */
typedef struct __lmk_Context {
    /**
     * The name of the Landmark file this comes from.
     */
    lmk_String* filename;

    /**
     * The name of the Landmark function this comes from. This includes all parameters and things like that.
     */
    lmk_String* function;

    /**
     * The line number we are quoting here.
     */
    size_t line;

    /**
     * The column number that this context is quoting here.
     */
    size_t column;

    /**
     * Structured async stack trace linkage.
     */
    struct __lmk_Context* parent;

    /**
     * Lifetime references active for this frame.
     */
    lmk_Lifetime* staticLifetime;
    lmk_Lifetime* localLifetime;
    lmk_Lifetime* objectLifetime;
} lmk_Context;

/**
 * Compact async call scope used by ergonomic high-level wrappers.
 */
typedef struct __lmk_TaskScope {
    lmk_Lifetime* lifetime;
    struct __lmk_Thread* thread;
    lmk_Context context;
    struct __lmk_Task* task;
} lmk_TaskScope;

inline static lmk_TaskScope lmk_task_scope(lmk_Lifetime* lifetime,
                                           struct __lmk_Thread* thread,
                                           lmk_Context context,
                                           struct __lmk_Task* task) {
    lmk_TaskScope scope = {
        .lifetime = lifetime,
        .thread = thread,
        .context = context,
        .task = task
    };
    return scope;
}

/**
 * A structure that represents the stack of any given thread.
 */
typedef struct __lmk_Stack {
    /**
     * The index of the current stack frame.
     */
    size_t current;

    /**
     * The current capacity of this stack.
     */
    size_t capacity;

    /**
     * The stack that was allocated for this
     */
    lmk_Context* data;
} lmk_CallStack;

/**
 * A structure that represents a single isolate of execution of Landmark code. This actually tucks away all of the inconvenient
 * logic of managing juggling different event loops in different threads. Kind of.
 */
typedef struct __lmk_Thread {
    /**
     * The event loop for this thread. Only used internally by the runtime and you don't ever need to use this directly. You would in
     * fact be unable to as its not one of the properties exposed in Landmark's end of the codebase.
     */
    uv_loop_t* eventLoop;

    /**
     * The ID of this thread. This matches the OS dependent
     */
    uv_thread_t threadID;

    /**
     * This thread's stack.
     */
    lmk_CallStack stack;

    /**
     * Tokio-style cooperative runtime state bound to this loop.
     */
    struct __lmk_Runtime* runtime;

    /**
     * Thread scheduling classification.
     */
    lmk_ThreadKind kind;

    /**
     * Is this the primary thread?
     */
    uint8_t primary;

    /**
     * Whether the thread's event loop is active.
     */
    atomic_uchar active;

    /**
     * Human-readable identifier for diagnostics/logging.
     */
    lmk_String* name;

    /**
     * This thread's handle to its standard input stream.
     */
    struct __lmk_LandmarkTTYStream* stdIn;

    /**
     * This thread's handle to its standard output stream.
     */
    struct __lmk_LandmarkTTYStream* stdOut;

    /**
     * This thread's handle to its standard error stream.
     */
    struct __lmk_LandmarkTTYStream* stdErr;

    /** Serialize redirected console writes on this event loop. */
    struct __lmk_FileWrite* writeHead;
    struct __lmk_FileWrite* writeTail;

    /**
     * Structured uncaught error captured at thread-level.
     */
    lmk_LandmarkError* uncaught_error;
} lmk_Thread;

typedef struct lm_Task lm_Task;

/**
 * This is fair to be honest.
 */
typedef struct LMK_CACHE_ALIGNED __lmk_Task {
    /**
     * The current state of this task.
     */
    lmk_TaskStatus state;

    /**
     * The current task handle that's blocking this task. It is basically what we poll for to see if the task can be continued.
     */
    lmk_TaskHandle* handle;

    /**
     * The function to call that should modify the state of this task itself.
     */
    lmk_TaskCallback callback;

    /**
     * Runtime private payload used by the scheduler and async adapters.
     */
    void* data;

    /**
     * Optional local lifetime pinned while the task is in-flight.
     */
    lmk_Lifetime* localLifetime;

    /**
     * Optional object lifetime pinned while the task is in-flight.
     */
    lmk_Lifetime* objectLifetime;

    /**
     * Internal queue linkage.
     */
    struct __lmk_Task* next;
    struct __lmk_Task* prev;

    /**
     * Runtime instance that owns this task.
     */
    struct __lmk_Runtime* runtime;
    uint8_t releasePending;
    atomic_uchar exceptionFlag;
    lmk_LandmarkError* exception;
    lmk_TaskCatchCallback catchHandler;
    void* catchUserData;
    /**
     * Cooperative scheduling context and state for CPU-bound yielding.
     */
    ucontext_t context;
    /* A stackful task belongs to the event loop that created its context.
     * The task it awaits owns the wakeup until it publishes its result. */
    uint8_t resumable;
    struct __lmk_Task* waitingFor;
    struct __lmk_Task* nextWaiter;
    void* sanitizerStack;
    uint8_t contextInitialized;
    uint8_t contextFastPath;
    uint8_t contextYielded;
    size_t executionBudget;
    /**
     * Fixed-size stack reserved for ucontext execution.
     */
    size_t stackSize;
    uint8_t* stack;
    void *stackMapping;
    size_t stackMappingSize;

    struct __lmk_Task* prevWaiter;
    struct lm_Task* waitingHandle;
    struct lm_Mutex* waitingMutex;
    struct lm_ChannelWait* waitingChannel;
    struct lm_Task* landmarkHandle;
    void* waitResource;
    uint8_t cancellationRequested;
    /* Cleanup may itself suspend. Keep its cancellation mask on this stack's
     * scheduler record, never in thread-local state shared by other tasks. */
    unsigned cleanupDepth;
    bool propagating;
    lmk_LandmarkError *awaitError;
    struct lm_Trace *trace;
    struct lm_Frame *regionFrame;
} lmk_Task;

typedef struct __lmk_FrameCapture {
    size_t count;
    void** values;
} lmk_FrameCapture;

typedef struct __lmk_Completer {
    lmk_CompleterState state;
    lmk_CompleterPoll poll;
    void* value;
    void* userData;
} lmk_Completer;

typedef struct __lmk_OffloadRequest {
    uv_work_t work;
    struct __lmk_Runtime* runtime;
    lmk_Task* task;
    lmk_OffloadWorkUnified worker;
    lmk_OffloadComplete complete;
    lmk_Context context;
    void* receiver;
    size_t argCount;
    void** args;
    void* result;
    int status;
} lmk_OffloadRequest;

typedef struct __lmk_TaskNode {
    struct __lmk_TaskNode* next;
    struct __lmk_TaskNode* prev;
    lmk_Task* task;
} lmk_TaskNode;

typedef struct LMK_CACHE_ALIGNED __lmk_RuntimeSchedulerState {
    uv_mutex_t localLock;
    atomic_uchar schedulerActive;
    size_t executionBudget;
    size_t executionBudgetUsed;
    atomic_size_t localSize;
    lmk_Task* localHead;
    lmk_Task* localTail;
    lmk_Task* currentTask;
    ucontext_t schedulerContext;
    void* sanitizerStack;
    const void* schedulerBottom;
    size_t schedulerSize;
    size_t pendingResults;
    /* A dispatch turn ends on either work count or elapsed monotonic time.
     * Stack accounting includes guard pages and idle cached mappings. */
    uint64_t turnStart, timeSlices;
    size_t stackSize, stackMappings, stackBytes, parked;
} lmk_RuntimeSchedulerState;

typedef struct LMK_CACHE_ALIGNED __lmk_Runtime {
    uv_loop_t* loop;
    uv_idle_t scheduler;
    uv_async_t wake;
    struct __lmk_Thread* owner;
    lmk_RuntimeSchedulerState schedulerState;
    struct lm_IO *ioObjects;
    bool inputBusy;
    /* Dedicated loops never steal work. Keep their live producers linked
     * so a parent cancellation can interrupt pending I/O on this loop. */
    bool isolated;
    bool initializingGlobals;
    struct lm_Task *producers;
    /* Completed resumable callbacks only. Their saved contexts point into
     * these exact task records and resume on this loop's scheduler. */
    lmk_Task *idleCoroutines;
    size_t idleCoroutineCount;
    /* Native request scratch space cannot escape into a Landmark result. */
    lmk_Lifetime *idleScratch[64];
    size_t idleScratchCount;
    /* Inactive timers are loop-affine and may be reused after a waiter returns. */
    struct lm_StreamDeadline *idleDeadlines[64];
    size_t idleDeadlineCount;
} lmk_Runtime;

typedef struct __lmk_IoBuffer {
    size_t capacity;
    size_t length;
    char* data;
    uv_buf_t uv;
} lmk_IoBuffer;

typedef struct __lmk_LandmarkTTYStream {
    uv_tty_t handle;
    lmk_Thread* thread;
    uv_file fd;
    int readable;
    atomic_size_t refCount;
    atomic_uchar open;
    atomic_uchar closing;
    uint8_t exclusiveAccess;
} lmk_LandmarkTTYStream;

typedef struct __lmk_UvRequest {
    lmk_UvRequestKind kind;
    struct __lmk_Runtime* runtime;
    struct __lmk_Task* task;
    lmk_Context context;
    lmk_Lifetime* lifetime;
    lmk_Lifetime* staticLifetime;
    lmk_Lifetime* localLifetime;
    lmk_Lifetime* objectLifetime;
    atomic_uchar completed;
    int status;
    ssize_t result;
    void* pointerResult;
    void* userData;
    /* Only exclusive stream owners can abort a queued write by closing it. */
    void (*abortStream)(void *);
    lmk_IoBuffer* buffer;
    lmk_LandmarkTTYStream* ttyStream;
    struct __lmk_UvHandleBase* handleOwner;
    struct sockaddr_storage address;
    uv_stat_t previousStat;
    uv_stat_t currentStat;
    char* primaryText;
    char* secondaryText;
    unsigned int flags;
    unsigned int events;
    /* Scandir entries are copied before libuv releases its private storage. */
    uv_dirent_t *entries;
    size_t entryCount, entryIndex;
    union {
        uv_write_t write;
        uv_connect_t connect;
        uv_shutdown_t shutdown;
        uv_udp_send_t udpSend;
        uv_fs_t fs;
        uv_getaddrinfo_t addrinfo;
        uv_getnameinfo_t nameinfo;
    } req;
} lmk_UvRequest;

typedef struct __lmk_UvHandleBase {
    lmk_Thread* thread;
    lmk_Runtime* runtime;
    lmk_Context context;
    lmk_Lifetime* lifetime;
    lmk_Lifetime* staticLifetime;
    lmk_Lifetime* localLifetime;
    lmk_Lifetime* objectLifetime;
    uv_handle_t* handle;
    struct __lmk_UvRequest* pendingRead;
    struct __lmk_UvRequest* pendingAccept;
    bool listening, connectionReady;
    struct __lmk_UvRequest* pendingEvent;
    atomic_uchar open;
    atomic_uchar closing;
} lmk_UvHandleBase;

typedef struct __lmk_UvTcp {
    lmk_UvHandleBase base;
    uv_tcp_t handle;
} lmk_UvTcp;

typedef struct __lmk_UvUdp {
    lmk_UvHandleBase base;
    uv_udp_t handle;
} lmk_UvUdp;

typedef struct __lmk_UvPipe {
    lmk_UvHandleBase base;
    uv_pipe_t handle;
} lmk_UvPipe;

typedef struct __lmk_UvTty {
    lmk_UvHandleBase base;
    uv_tty_t handle;
} lmk_UvTty;

typedef struct __lmk_UvTimer {
    lmk_UvHandleBase base;
    uv_timer_t handle;
    /* A reusable timer retains one unread sequence number, never a queue. */
    int64_t ticks, delivered;
    uint64_t generation;
} lmk_UvTimer;

typedef struct __lmk_UvSignal {
    lmk_UvHandleBase base;
    uv_signal_t handle;
} lmk_UvSignal;

typedef struct __lmk_UvFsEvent {
    lmk_UvHandleBase base;
    uv_fs_event_t handle;
} lmk_UvFsEvent;

typedef struct __lmk_UvFsPoll {
    lmk_UvHandleBase base;
    uv_fs_poll_t handle;
} lmk_UvFsPoll;

/**
 * A structure representing the environment that of a function at any given point in time.
 */
typedef struct __lmk_Environment {
    /**
     * The thread that is powering this environment.
     */
    lmk_Thread* thread;

    /**
     * The arguments this environment were probably started with.
     */
    size_t argc;
    char **argv;
} lmk_Environment;

/**
 * The main thread where the entry point of the Landmark application is called from. This abstraction is used here to ensure we
 * maintain a semblance of consistency while running our program.
 */
extern lmk_Thread* $mainThread;

/**
 * @since 0.0.1
 *
 * @brief The list of all types found at compile time and the way the Landmark runtime keeps track of the type
 * of an object at runtime.
 */
extern lmk_TypeTable* $typeTable;

/**
 * The lifetime of the running program. Basically, where global memory goes. As long as the program is running, this lifetime would not and
 * should not ever be deallocated. This would result in undefined behaviour.
 */
/* Each independent Landmark loop owns its static arena. */
extern _Thread_local lmk_Lifetime* __static;

/**
 * The total number of objects that have been allocated since the start of this program. This is particularly useful because sometimes it is a useful debugging metric and
 * can be used to profile an application at different periods. I guess.
 */
extern int $objectCount;

// For managing the default thread and the state of threads internally.
lmk_Thread* __lmk_thread_initPrimary();
lmk_Environment* __lmk_env_init(char** args);
lmk_Context __lmk_context_make(lmk_String* file, lmk_String* function, size_t line, size_t column);
void __lmk_context_save(lmk_Thread* thread, lmk_Context context);
void __lmk_context_drop(lmk_Thread* thread);

// For allocating memory used by the runtime internally.
void* __lmk_chunk_alloc(size_t size);
void* __lmk_chunk_realloc(void* ptr, size_t size);
void* __lmk_chunk_calloc(size_t count, size_t size);
void __lmk_chunk_dealloc(void* address);

// For using strings inside the runtime internally...
lmk_String* __lmk_string_new(const char* data, size_t length, uint8_t growable);
void __lmk_string_destroy(lmk_String* string);

/* Native lifetime trees use explicit deallocation or retirement. They
 * cannot adopt a managed Context. A managed pin also retains the region,
 * and its final unpin can destroy the lifetime before returning. */
lmk_Lifetime* lmk_lifetime_new(lmk_Thread* thread);
lmk_Lifetime* lmk_lifetime_newClass(lmk_Thread* thread, lmk_LifetimeClass klass, lmk_Lifetime* parent);
lmk_Arena* lmk_arena_new(size_t capacity);
void lmk_lifetime_group(lmk_Lifetime* lifetime, lmk_Lifetime* other);
void lmk_lifetime_dealloc(lmk_Lifetime* lifetime);
void lmk_lifetime_retire(lmk_Lifetime *lifetime);
void lmk_lifetime_append(lmk_Lifetime* lifetime, void* address);
void lmk_lifetime_remove(lmk_Lifetime* lifetime, void* address);
lmk_Lifetime* lmk_lifetime_root(lmk_Lifetime* lifetime);
void lmk_lifetime_pin(lmk_Lifetime* lifetime);
void lmk_lifetime_unpin(lmk_Lifetime* lifetime);
uint8_t lmk_lifetime_canRelease(lmk_Lifetime* lifetime);
lmk_Chunk* lmk_lifetime_resolve_chunk(lmk_Lifetime* lifetime, const void* ptr, uint8_t allowSubChunk);
lmk_Chunk* lmk_alloc_resolve_chunk(const void* address);
/* Ownership barriers also recognize a deleted alias. Never dereference it. */
lmk_Chunk* lmk_alloc_resolve_storage(const void* address);
lmk_Chunk* lmk_mem_alloc(size_t size, int type);
void lmk_arena_deallocate(lmk_Arena* arena);
lmk_Chunk* lmk_arena_allocChunk(lmk_Arena* arena, size_t size, int type);
void lmk_mem_dealloc(lmk_Chunk* chunk);

/**
 * @since 0.0.2
 * @brief Find the nearest common ancestor of two lifetimes in the parent-ownership tree.
 *
 * Both lifetimes are walked toward the Static root.  The first node that appears in both
 * ancestry chains is returned.  Returns NULL only if neither lifetime shares any parent
 * (which cannot happen in a well-formed Landmark program because all lifetime trees are
 * rooted at the Static lifetime).
 *
 * This function is the foundation of the "Common Ancestor Optimization": when validating a
 * pointer that might belong to either a Local or an Object lifetime, callers can compute the
 * LCA once and then perform a single upward traversal starting from it rather than two
 * independent walks that would redundantly traverse shared ancestors.
 */
lmk_Lifetime* lmk_lifetime_common_ancestor(lmk_Lifetime* a, lmk_Lifetime* b);

/**
 * @since 0.0.2
 * @brief Test whether a specific lifetime directly owns the given pointer.
 *
 * Looks up the owning segment and searches its sorted intervals to check whether
 * @p ptr is the start address of a valid chunk allocated inside @p lifetime.
 * If @p allowSubChunk is non-zero the check is relaxed: a pointer that falls anywhere
 * within an existing chunk's user-data region also passes.
 *
 * Does NOT walk up the parent chain — use lmk_lifetime_validate_ptr for hierarchical lookup.
 */
uint8_t lmk_lifetime_contains(lmk_Lifetime* lifetime, const void* ptr, uint8_t allowSubChunk);

/**
 * @since 0.0.2
 * @brief Hierarchical pointer validity check across the full lifetime scope tree.
 *
 * Implements a bottom-up traversal strategy:
 *  1. Check @p localLifetime first (innermost scope).
 *  2. Check @p objectLifetime next.
 *  3. Walk up via the parent pointer until the Static root is reached.
 *
 * When both @p localLifetime and @p objectLifetime are provided, their common ancestor is
 * computed once (lmk_lifetime_common_ancestor) so that the shared prefix of the parent chain
 * is only traversed a single time, eliminating redundant validation hops on the hot path.
 *
 * @param ptr           Pointer to validate (user-data address, not chunk header).
 * @param localLifetime The Local lifetime for the current frame, or NULL.
 * @param objectLifetime The Object lifetime for the current frame, or NULL.
 * @param allowSubChunk Non-zero to accept interior (sub-chunk) pointers in addition to
 *                      exact chunk start addresses.
 * @return Non-zero if @p ptr is valid within any reachable lifetime.
 */
uint8_t lmk_lifetime_validate_ptr(const void* ptr, lmk_Lifetime* localLifetime, lmk_Lifetime* objectLifetime, uint8_t allowSubChunk);

// For managing the type table.
void lmk_table_init(size_t capacity);
void lmk_table_set(int position, lmk_Type type);
lmk_Type lmk_table_initType(const char* alias, int length, int code, size_t size);
lmk_Type lmk_table_typeOf(void* addr);

/**
 * @since 0.0.2
 * @brief Runtime reflection API — built on top of the pruned lmk_Chunk shadow header.
 *
 * All functions below are safe to call on any pointer produced by lmk_chunk_alloc.
 * Passing an unrecognised pointer (one whose backing chunk fails magic-byte validation)
 * causes lmk_reflect_type_of / lmk_reflect_size_of to return sentinel values rather than
 * panicking, making them safe to use in defensive assertions without crashing production code.
 */

/**
 * Return the lmk_Type descriptor for the object at @p addr.
 * Falls back to lmk_TypeUnsafeAny if @p addr is not a Landmark-managed allocation.
 */
lmk_Type lmk_reflect_type_of(void* addr);

/**
 * Return the allocation size (bytes of user data, excluding the chunk header) for the object
 * at @p addr.  Returns 0 for unrecognised pointers.
 */
size_t lmk_reflect_size_of(void* addr);

/**
 * Search the annotation list of @p type for an annotation whose name matches @p name
 * (compared by length then byte content; not NUL-terminated).
 * Returns a pointer to the matching lmk_Annotation entry, or NULL if not found.
 */
const lmk_Annotation* lmk_reflect_get_annotation(const lmk_Type* type, const char* name, size_t nameLen);

/**
 * Convenience wrapper: look up the runtime type of @p addr and then search its annotation
 * list for @p name.  Returns NULL if @p addr is unmanaged or the annotation is absent.
 */
const lmk_Annotation* lmk_reflect_get_object_annotation(void* addr, const char* name, size_t nameLen);

/**
 * Attach runtime member metadata for a previously-registered type-table entry.
 * Property/method arrays are externally owned (typically static compiler output).
 * Returns 0 on success or a negative UV_E* style error.
 */
int lmk_reflect_register_members(int typeId,
                                 const lmk_ReflectProperty* properties,
                                 size_t propertyCount,
                                 const lmk_ReflectMethod* methods,
                                 size_t methodCount);

size_t lmk_reflect_get_properties(const lmk_Type* type, const lmk_ReflectProperty** outProperties);
size_t lmk_reflect_get_methods(const lmk_Type* type, const lmk_ReflectMethod** outMethods);
const lmk_ReflectProperty* lmk_reflect_get_property(const lmk_Type* type, const char* name, size_t nameLen);
const lmk_ReflectMethod* lmk_reflect_get_method(const lmk_Type* type, const char* name, size_t nameLen);
const lmk_ReflectProperty* lmk_reflect_get_property_str(const lmk_Type* type, const char* name);
const lmk_ReflectMethod* lmk_reflect_get_method_str(const lmk_Type* type, const char* name);

const lmk_Annotation* lmk_reflect_get_property_annotation(const lmk_ReflectProperty* property,
                                                          const char* name,
                                                          size_t nameLen);
const lmk_Annotation* lmk_reflect_get_method_annotation(const lmk_ReflectMethod* method,
                                                        const char* name,
                                                        size_t nameLen);

int lmk_reflect_get_property_value(void* instance,
                                   const char* fieldName,
                                   size_t fieldNameLen,
                                   void* outValue,
                                   size_t outSize);
int lmk_reflect_set_property_value(void* instance,
                                   const char* fieldName,
                                   size_t fieldNameLen,
                                   const void* value,
                                   size_t valueSize);
void* lmk_reflect_get_property_ptr(void* instance,
                                   const char* fieldName,
                                   size_t fieldNameLen,
                                   size_t* outSize);

void* lmk_reflect_invoke_method(void* instance,
                                const char* methodName,
                                size_t methodNameLen,
                                lmk_Context parentContext,
                                size_t argCount,
                                void** args,
                                int* outStatus);
void* lmk_reflect_invoke_method_str(void* instance,
                                    const char* methodName,
                                    lmk_Context parentContext,
                                    size_t argCount,
                                    void** args,
                                    int* outStatus);

// For managing memory kind of.
void* lmk_chunk_alloc(lmk_Lifetime* lifetime, size_t size, int type);
void lmk_chunk_dealloc(lmk_Lifetime* lifetime, void* mem);
void lmk_libc_free(void* chunk);
void* lmk_libc_malloc(size_t size);
void* lmk_arena_alloc(lmk_Arena* arena, size_t size, int type);
void* lmk_arena_realloc(lmk_Arena* arena, void* mem, size_t size);
void lmk_arena_free(void* mem);

// For reading memory.
uint8_t* lmk_getRawOf(void* value);
uint64_t lmk_getReference(void* value);
uint8_t lmk_ptr_getByteAt(void* ptr, int i);
void lmk_ptr_setByteAt(mut void* ptr, int i, uint8_t value);
void* lmk_checkValidPointer(uint64_t address);
void* lmk_ptr_getValueAtOffset(void* ptr, int offset, int size, uint8_t unsafe);
void lmk_ptr_setValueAtOffset(void* ptr, int offset, int size, void* value, uint8_t isUnsafe);
int lmk_ptr_size(void* ptr);

// For string manipulation and things like that.
lmk_String* lmk_string_new(lmk_Lifetime* lifetime, char* data, size_t length, uint8_t growable);
void lmk_string_destroy(lmk_Lifetime* lifetime, lmk_String* string);

// For threading.
lmk_Thread* lmk_thread_init();
lmk_Thread* lmk_thread_initKind(lmk_ThreadKind kind);
lmk_Thread* lmk_thread_initNamed(const char* name);
lmk_Thread* lmk_thread_initKindNamed(lmk_ThreadKind kind, const char* name);
int lmk_thread_start(lmk_Thread* thread, lmk_ThreadEntryPoint entry);
int lmk_thread_setup(lmk_Thread* thread);
void lmk_thread_join(lmk_Thread* thread);
lmk_Thread* lmk_thread_getCallingThread(void);
lmk_Environment* lmk_env_init(lmk_Lifetime* lifetime, lmk_Thread* thread);
size_t lmk_thread_count(void);
lmk_Thread* lmk_thread_at(size_t index);

// Runtime scheduler and task APIs.
int lmk_runtime_init(lmk_Runtime* runtime, uv_loop_t* loop, size_t budget);
void lmk_runtime_shutdown(lmk_Runtime* runtime);
/* Enqueue a previously detached task exactly once. A foreign producer
 * must keep the destination loop alive until it observes the notification.
 * A continuation or task with lifetime pins must wake on its original loop. */
void lmk_runtime_enqueue(lmk_Runtime* runtime, lmk_Task* task);
lmk_Task* lmk_task_spawn(lmk_Runtime* runtime, lmk_TaskCallback callback, void* data, lmk_Lifetime* localLifetime, lmk_Lifetime* objectLifetime);
/* Stackful tasks retain their current call chain across yield and park. */
lmk_Task* lmk_task_spawn_resumable(lmk_Runtime*, lmk_TaskCallback, void*, lmk_Lifetime*, lmk_Lifetime*);
lmk_Task* lmk_task_current(void);
void lmk_task_park(void);
void lmk_task_complete(lmk_Task* task);
void lmk_task_pool_init(size_t blockSize);
void lmk_task_pool_deinit(void);
lmk_Task* lmk_task_alloc(void);
void lmk_task_release(lmk_Task* task);
size_t lmk_runtime_task_load(lmk_Runtime* runtime);
void lmk_task_set_catch(lmk_Task* task, lmk_TaskCatchCallback handler, void* userData);
void lmk_task_raise_error(lmk_Task* task, lmk_Lifetime* lifetime, const char* code, const char* reason, const char* message);
void lmk_task_yield(void);
void landmark_task_yield(void);

// Sync-to-async offloading.
lmk_Task* lmk_runtime_offload(lmk_Runtime* runtime,
                              lmk_Context parentContext,
                              lmk_OffloadWorkUnified worker,
                              lmk_OffloadComplete complete,
                              void* optionalReceiver,
                              size_t argCount,
                              ...);

// Completer and frame helpers.
lmk_Completer* lmk_completer_new(lmk_Lifetime* lifetime, lmk_CompleterPoll poll, void* userData);
void lmk_completer_destroy(lmk_Lifetime* lifetime, lmk_Completer* completer);
void lmk_completer_yield(lmk_Completer* completer, void* value);
void lmk_completer_resolve(lmk_Completer* completer, void* value);
void lmk_uv_request_cancel(lmk_UvRequest* request);
uint8_t lmk_completer_poll(lmk_Completer* completer, lmk_Task* task);
lmk_Task* lmk_task_spawn_completer(lmk_Runtime* runtime, lmk_Completer* completer, void* data, lmk_Lifetime* localLifetime, lmk_Lifetime* objectLifetime);

lmk_FrameCapture* lmk_frame_capture(lmk_Lifetime* lifetime, size_t count, ...);
void lmk_frame_capture_destroy(lmk_Lifetime* lifetime, lmk_FrameCapture* capture);
void* lmk_execution_frame_call(lmk_ExecutionFrame frame, void* receiver, lmk_Context parentContext, ...);
void* lmk_execution_frame_callv(lmk_ExecutionFrame frame, void* receiver, lmk_Context parentContext, va_list args);

// For retrieving the type of a variable at runtime.
void lmk_runtime_panic(lmk_Thread* isolate, lmk_String* string);
lmk_LandmarkError* lmk_runtime_error_new(lmk_Lifetime* lifetime, const char* code, const char* reason, const char* message);
void lmk_runtime_log_error(const lmk_LandmarkError* error);
void __lmk_runtime_invoke_on_panic(lmk_Thread* thread, lmk_LandmarkError* error);
void __lmk_runtime_invoke_on_exit(lmk_Thread* thread, int exitCode);

// For console I/O streaming.
void lmk_io_printStdout(lmk_Thread* isolate, lmk_String* str);
void lmk_io_printStdErr(lmk_Thread* isolate, lmk_String* str);
void lmk_io_readStdIn(lmk_Thread* isolate, lmk_String* output, lmk_Task* task);

// Libuv async bridge and I/O wrappers.
lmk_IoBuffer* lmk_io_buffer_new(lmk_Lifetime* lifetime, size_t capacity);
void lmk_io_buffer_reset(lmk_IoBuffer* buffer);
void lmk_io_buffer_prepare_uv(lmk_IoBuffer* buffer);
int lmk_io_parse_ip_address(const char* ip, int port, struct sockaddr_storage* outAddr);
lmk_Completer* lmk_uv_request_completer(lmk_Lifetime* lifetime, lmk_UvRequest* request);
uint8_t lmk_uv_request_poll(lmk_Completer* completer, lmk_Task* task);
uint8_t lmk_uv_request_is_complete(lmk_UvRequest* request);
int lmk_uv_request_status(lmk_UvRequest* request);
ssize_t lmk_uv_request_result(lmk_UvRequest* request);
void* lmk_uv_request_pointer(lmk_UvRequest* request);

lmk_UvTcp* lmk_uv_tcp_new(lmk_Lifetime* lifetime, lmk_Thread* thread, lmk_Context parentContext);
int lmk_uv_listen(lmk_UvHandleBase* base, int backlog);
int lmk_uv_tcp_bind(lmk_UvTcp* tcp, const struct sockaddr* address, unsigned int flags);
lmk_UvRequest* lmk_uv_tcp_connect(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_UvTcp* tcp, const struct sockaddr* address);
lmk_UvRequest* lmk_uv_tcp_accept(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_UvTcp* server, lmk_UvTcp* client, int backlog);

/* A concrete family requests an OS descriptor before the first bind. */
lmk_UvUdp* lmk_uv_udp_new_ex(lmk_Lifetime* lifetime, lmk_Thread* thread, lmk_Context parentContext,
                             unsigned family, int *status);
lmk_UvUdp* lmk_uv_udp_new(lmk_Lifetime* lifetime, lmk_Thread* thread, lmk_Context parentContext);
int lmk_uv_udp_bind(lmk_UvUdp* udp, const struct sockaddr* address, unsigned int flags);
int lmk_uv_udp_connect(lmk_UvUdp* udp, const struct sockaddr* address);
lmk_UvRequest* lmk_uv_udp_send(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_UvUdp* udp, lmk_IoBuffer* buffer, const struct sockaddr* address);
lmk_UvRequest* lmk_uv_udp_recv(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_UvUdp* udp, lmk_IoBuffer* buffer, unsigned int flags);

lmk_UvPipe* lmk_uv_pipe_new(lmk_Lifetime* lifetime, lmk_Thread* thread, lmk_Context parentContext, int ipc);
int lmk_uv_pipe_bind(lmk_UvPipe* pipe, const char* name);
int lmk_uv_pipe_open(lmk_UvPipe* pipe, int fd);
lmk_UvRequest* lmk_uv_pipe_connect(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_UvPipe* pipe, const char* name);
lmk_UvRequest* lmk_uv_pipe_accept(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_UvPipe* server, lmk_UvPipe* client, int backlog);

lmk_UvTty* lmk_uv_tty_new(lmk_Lifetime* lifetime, lmk_Thread* thread, lmk_Context parentContext, uv_file fd, int readable);
int lmk_uv_tty_set_mode(lmk_UvTty* tty, uv_tty_mode_t mode);
int lmk_uv_tty_reset_mode(void);

/* The caller keeps the private transfer handle open through completion. */
lmk_UvRequest *lmk_uv_stream_pass(lmk_TaskScope scope, uv_stream_t *stream,
                                  lmk_IoBuffer *buffer, uv_stream_t *transfer);
lmk_UvRequest* lmk_uv_stream_write(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_stream_t* stream, lmk_IoBuffer* buffer);
lmk_UvRequest* lmk_uv_stream_read(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_stream_t* stream, lmk_IoBuffer* buffer);
lmk_UvRequest* lmk_uv_stream_shutdown(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_stream_t* stream);

lmk_UvRequest* lmk_uv_fs_open(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_loop_t* loop, const char* path, int flags, int mode);
lmk_UvRequest* lmk_uv_fs_read(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_loop_t* loop, uv_file file, lmk_IoBuffer* buffer, int64_t offset);
lmk_UvRequest* lmk_uv_fs_write(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_loop_t* loop, uv_file file, lmk_IoBuffer* buffer, int64_t offset);
lmk_UvRequest* lmk_uv_fs_close(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_loop_t* loop, uv_file file);
lmk_UvRequest* lmk_uv_fs_stat(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_loop_t* loop, const char* path);
lmk_UvRequest* lmk_uv_fs_scandir(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_loop_t* loop, const char* path, int flags);
/* The caller cleans extended requests after copying callback-owned results. */
lmk_UvRequest *lmk_uv_fs_begin(lmk_TaskScope scope);
void lmk_uv_fs_ready(uv_fs_t *req);
void lmk_uv_fs_submitted(lmk_UvRequest *request, int status);
lmk_UvRequest *lmk_uv_fs_change(lmk_TaskScope scope, uv_fs_type kind, uv_file fd,
                                 const char *path, const char *destination, int64_t length);
int lmk_uv_fs_scandir_next(lmk_UvRequest* request, uv_dirent_t* entry);

lmk_UvTimer* lmk_uv_timer_new(lmk_Lifetime* lifetime, lmk_Thread* thread, lmk_Context parentContext);
/* Zero repeat is the auto-closing sleep path. A positive repeat registers
 * the first wait on a reusable timer. Call next for subsequent ticks and
 * close the handle when finished. Cancelling a tick only detaches that wait. */
lmk_UvRequest* lmk_uv_timer_wait(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_UvTimer* timer, uint64_t timeout, uint64_t repeat);
int lmk_uv_timer_start(lmk_UvTimer *timer, uint64_t delay, uint64_t repeat);
lmk_UvRequest *lmk_uv_timer_next(lmk_TaskScope scope, lmk_UvTimer *timer);
int lmk_uv_timer_stop(lmk_UvTimer* timer);

/**
 * @since 0.0.3
 *
 * @brief High-level "sleep" for a task — created a one-shot timer and
 * returns the request handle.
 *
 * This is a convenience wrapper around lmk_uv_timer_new + lmk_uv_timer_wait.
 * The caller should store the returned request, set
 *   task->state = lmk_TaskBlocked;
 * and return.  When the timeout expires the timer callback re-enqueues the
 * task, at which point the caller can inspect the request status via
 * lmk_uv_request_is_complete / lmk_uv_request_status.
 *
 * Example (two-phase task callback):
 *
 *   typedef struct { lmk_UvRequest* sleepReq; ... } MyData;
 *
 *   static void my_task(lmk_Task* task, void* raw) {
 *       MyData* d = raw;
 *       if (is_undefined(d->sleepReq)) {
 *           lmk_Context ctx = { .staticLifetime = __static, .localLifetime = d->local };
 *           d->sleepReq = landmark_task_sleep(d->local, d->thread, task, ctx, 300);
 *           task->state = lmk_TaskBlocked;
 *           return;
 *       }
 *       // Timer fired — do work, then complete.
 *       lmk_task_complete(task);
 *   }
 *
 * @param lifetime  Arena lifetime that owns the timer and request allocations.
 * @param thread    The thread whose event loop will drive the timer.
 * @param task      The task to wake when the timer expires.
 * @param ctx       Execution context (needs staticLifetime + localLifetime).
 * @param ms        Timeout in milliseconds (one-shot, repeat = 0).
 * @return A fully-initialised lmk_UvRequest, or null on allocation failure.
 */
lmk_UvRequest* landmark_task_sleep(lmk_Lifetime* lifetime, lmk_Thread* thread, lmk_Task* task, lmk_Context ctx, uint64_t ms);
lmk_UvRequest* landmark_task_sleep_scope(lmk_TaskScope scope, uint64_t ms);

lmk_UvSignal* lmk_uv_signal_new(lmk_Lifetime* lifetime, lmk_Thread* thread, lmk_Context parentContext);
lmk_UvRequest* lmk_uv_signal_wait(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_UvSignal* signalHandle, int signum);
int lmk_uv_signal_stop(lmk_UvSignal* signalHandle);

lmk_UvFsEvent* lmk_uv_fs_event_new(lmk_Lifetime* lifetime, lmk_Thread* thread, lmk_Context parentContext);
lmk_UvRequest* lmk_uv_fs_event_wait(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_UvFsEvent* eventHandle, const char* path, unsigned int flags);
int lmk_uv_fs_event_stop(lmk_UvFsEvent* eventHandle);

lmk_UvFsPoll* lmk_uv_fs_poll_new(lmk_Lifetime* lifetime, lmk_Thread* thread, lmk_Context parentContext);
lmk_UvRequest* lmk_uv_fs_poll_wait(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_UvFsPoll* pollHandle, const char* path, unsigned int interval);
int lmk_uv_fs_poll_stop(lmk_UvFsPoll* pollHandle);

lmk_UvRequest* lmk_uv_getaddrinfo(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_loop_t* loop, const char* node, const char* service, const struct addrinfo* hints);
lmk_UvRequest* lmk_uv_getnameinfo(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_loop_t* loop, const struct sockaddr* address, int flags);
void lmk_uv_freeaddrinfo(struct addrinfo* addressInfo);

lmk_UvRequest* lmk_uv_stdin_read(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_Thread* thread, lmk_IoBuffer* buffer);
lmk_LandmarkTTYStream* lmk_tty_stream_acquire(lmk_Thread* thread, uv_file fd, int readable, uint8_t exclusiveAccess, int* outStatus);
void lmk_tty_stream_release(lmk_LandmarkTTYStream* stream);
uv_stream_t* lmk_tty_stream_uv(lmk_LandmarkTTYStream* stream);

int lmk_uv_tcp_reset(lmk_UvHandleBase *handle);
int lmk_uv_handle_close(lmk_UvHandleBase* handle);

/**
 * @since 0.0.2
 *
 * Return the address of the user-data region that immediately follows a lmk_Chunk header.
 * This replaces the former `$this` field that was stored redundantly inside the header.
 */
#define lmk_chunk_data(chunk) ((void*)((uint8_t*)(chunk) + sizeof(lmk_Chunk)))

/**
 * @since 0.0.1
 *
 * Helper function used to internally validate whether a chunk is actually fine and safe to handle with the Landmark runtime. Basically validates if this
 * was allocated using the Landmark pipeline or not. This validates the address it is given as if it were an actual Landmark Chunk of memory.
 */
inline static uint8_t lmk_mem_validate(void* address) {
    lmk_Chunk* chunk = address;
    return is_not_undefined(chunk) && chunk->$magic0 == LMK_OBJ_MAGIC0 && chunk->$magic1 == LMK_OBJ_MAGIC1 && chunk->$magic2 == LMK_OBJ_MAGIC2;
}

/**
 * @since 0.0.1
 *
 * Helper function used to internally validate whether or not a chunk is actually fine and safe to handle with the Landmark runtime. Basically validates if this
 * was allocated using the Landmark pipeline or not. This validates the address like as if it is memory referenced by a Chunk as metadata. Basically, memory that
 * would contain user defined information.
 */
inline static uint8_t lmk_alloc_validate(void* address) {
    //? Break apart at the seams.
    if (is_undefined(address)) {
        return false;
    }

    return is_not_undefined(lmk_alloc_resolve_chunk(address));
}

/**
 * @since 0.0.1
 *
 * Utility function used to return the address where we expect the metadata for any chunk of memory allocated using the landmark
 * runtime to be found. Does not validate it so the caller is in charge of doing that.
 */
inline static lmk_Chunk* lmk_alloc_getChunk(void* address) {
    return lmk_alloc_resolve_chunk(address);
}

typedef struct lm_Task lm_Task;

#endif  // __std_lmk_runtime
