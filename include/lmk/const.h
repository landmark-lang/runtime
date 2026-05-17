#ifndef __std_lmk_runtime
#define __std_lmk_runtime

#include <stdint.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stddef.h>
#include <uv.h>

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
#define true (1)
#define false (0)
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
struct __lmk_Environment;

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
typedef void* (*lmk_ExecutionFrame)(void* receiver, struct __lmk_Context parent, va_list args);
typedef void* (*lmk_OffloadWork)(void* payload);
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
     * The data allocated by this arena.
     */
    uint8_t* data;
} lmk_Arena;

/**
 * One of the more opaque and lower level types in the Landmark runtime. You would only see this when you are working with creating a memory allocator.
 * It is what the implementation agnostic memory allocation function ACTUALLY works with. It is also the foundation behind runtime reflection in Landmark
 * and how we would get (or at leas try to get) a lot of reusability in C.
 */
typedef struct __lmk_Chunk {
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
     * A pointer to the chunk of memory that this Droppable represents. Well... this is supposed to be for easy access. This also means that we
     * can just terminate the program when this is not the expected value too.
     */
    void* $this;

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
} lmk_Chunk;

/**
 * A structure used to internally represent a lifetime. None of the fields get exposed to the Landmark environment so this is fair game. Inside
 * of Landmark, the Lifetime type is very opaque.
 */
typedef struct __lmk_Lifetime {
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
     * Is this the primary thread?
     */
    uint8_t primary;

    /**
     * This thread's handle to its standard input stream.
     */
    uv_tty_t* stdIn;

    /**
     * This thread's handle to its standard output stream.
     */
    uv_tty_t* stdOut;

    /**
     * This thread's handle to its standard error stream.
     */
    uv_tty_t* stdErr;

    /**
     * The error this thread has come across.
     */
    void* error;
} lmk_Thread;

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

    /**
     * Runtime instance that owns this task.
     */
    struct __lmk_Runtime* runtime;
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
    lmk_OffloadWork worker;
    lmk_OffloadComplete complete;
    void* payload;
    void* result;
    int status;
    struct __lmk_OffloadRequest* next;
} lmk_OffloadRequest;

typedef struct LMK_CACHE_ALIGNED __lmk_RuntimeSchedulerState {
    uv_mutex_t readyLock;
    atomic_uchar schedulerActive;
    // Keep queue metadata with scheduler state to avoid false sharing with offload producers.
    size_t budget;
    size_t budgetUsed;
    lmk_Task* readyHead;
    lmk_Task* readyTail;
} lmk_RuntimeSchedulerState;

typedef struct LMK_CACHE_ALIGNED __lmk_RuntimeCompletionState {
    uv_mutex_t completedLock;
    lmk_OffloadRequest* completedHead;
    lmk_OffloadRequest* completedTail;
} lmk_RuntimeCompletionState;

typedef struct LMK_CACHE_ALIGNED __lmk_Runtime {
    uv_loop_t* loop;
    uv_idle_t scheduler;
    uv_async_t wake;
    lmk_RuntimeSchedulerState schedulerState;
    lmk_RuntimeCompletionState completionState;
} lmk_Runtime;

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
extern lmk_Lifetime* __static;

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

// For managing memory and lifetimes.
lmk_Lifetime* lmk_lifetime_new(lmk_Thread* thread);
lmk_Lifetime* lmk_lifetime_newClass(lmk_Thread* thread, lmk_LifetimeClass klass, lmk_Lifetime* parent);
lmk_Arena* lmk_arena_new(size_t capacity);
void lmk_lifetime_group(lmk_Lifetime* lifetime, lmk_Lifetime* other);
void lmk_lifetime_dealloc(lmk_Lifetime* lifetime);
void lmk_lifetime_append(lmk_Lifetime* lifetime, void* address);
void lmk_lifetime_remove(lmk_Lifetime* lifetime, void* address);
void lmk_lifetime_move(lmk_Lifetime* destination, void* address);
lmk_Lifetime* lmk_lifetime_root(lmk_Lifetime* lifetime);
void lmk_lifetime_pin(lmk_Lifetime* lifetime);
void lmk_lifetime_unpin(lmk_Lifetime* lifetime);
uint8_t lmk_lifetime_canRelease(lmk_Lifetime* lifetime);
lmk_Chunk* lmk_mem_alloc(size_t size, int type);
void lmk_arena_deallocate(lmk_Arena* arena);
lmk_Chunk* lmk_arena_allocChunk(lmk_Arena* arena, size_t size, int type);
void lmk_mem_dealloc(lmk_Chunk* chunk);

// For managing the type table.
void lmk_table_init(size_t capacity);
void lmk_table_set(int position, lmk_Type type);
lmk_Type lmk_table_initType(const char* alias, int length, int code, size_t size);
lmk_Type lmk_table_typeOf(void* addr);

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
int lmk_thread_start(lmk_Thread* thread, lmk_ThreadEntryPoint entry);
void lmk_thread_setup(lmk_Thread* thread);
void lmk_thread_join(lmk_Thread* thread);
lmk_Thread* lmk_thread_getCallingThread(void);
lmk_Environment* lmk_env_init(lmk_Lifetime* lifetime, lmk_Thread* thread);

// Runtime scheduler and task APIs.
void lmk_runtime_init(lmk_Runtime* runtime, uv_loop_t* loop, size_t budget);
void lmk_runtime_shutdown(lmk_Runtime* runtime);
void lmk_runtime_enqueue(lmk_Runtime* runtime, lmk_Task* task);
lmk_Task* lmk_task_spawn(lmk_Runtime* runtime, lmk_TaskCallback callback, void* data, lmk_Lifetime* localLifetime, lmk_Lifetime* objectLifetime);
void lmk_task_complete(lmk_Task* task);
void lmk_task_pool_init(size_t blockSize);
void lmk_task_pool_deinit(void);
lmk_Task* lmk_task_alloc(void);
void lmk_task_release(lmk_Task* task);

// Sync-to-async offloading.
int lmk_runtime_offload(lmk_Runtime* runtime, lmk_Task* task, lmk_OffloadWork worker, lmk_OffloadComplete complete, void* payload);

// Completer and frame helpers.
lmk_Completer* lmk_completer_new(lmk_Lifetime* lifetime, lmk_CompleterPoll poll, void* userData);
void lmk_completer_destroy(lmk_Lifetime* lifetime, lmk_Completer* completer);
void lmk_completer_yield(lmk_Completer* completer, void* value);
void lmk_completer_resolve(lmk_Completer* completer, void* value);
uint8_t lmk_completer_poll(lmk_Completer* completer, lmk_Task* task);
lmk_Task* lmk_task_spawn_completer(lmk_Runtime* runtime, lmk_Completer* completer, void* data, lmk_Lifetime* localLifetime, lmk_Lifetime* objectLifetime);

lmk_FrameCapture* lmk_frame_capture(lmk_Lifetime* lifetime, size_t count, ...);
void lmk_frame_capture_destroy(lmk_Lifetime* lifetime, lmk_FrameCapture* capture);
void* lmk_execution_frame_call(lmk_ExecutionFrame frame, void* receiver, lmk_Context parentContext, ...);
void* lmk_execution_frame_callv(lmk_ExecutionFrame frame, void* receiver, lmk_Context parentContext, va_list args);

// For retrieving the type of a variable at runtime.
void lmk_runtime_panic(lmk_Thread* isolate, lmk_String* string);

// For console I/O streaming.
void lmk_io_printStdout(lmk_Thread* isolate, lmk_String* str);
void lmk_io_printStdErr(lmk_Thread* isolate, lmk_String* str);
void lmk_io_readStdIn(lmk_Thread* isolate, lmk_String* output, lmk_Task* task);

/**
 * @since 0.0.1
 *
 * Helper function used to internally validate whether or not a chunk is actually fine and safe to handle with the Landmark runtime. Basically validates if this
 * was allocated using the Landmark pipeline or not. This validates the address it is given as if it were an actual Landmark Chunk of memory.
 */
inline uint8_t lmk_mem_validate(void* address) {
    lmk_Chunk* chunk = (lmk_Chunk*)address;
    return is_not_undefined(chunk) && chunk->$magic0 == LMK_OBJ_MAGIC0 && chunk->$magic1 == LMK_OBJ_MAGIC1 && chunk->$magic2 == LMK_OBJ_MAGIC2;
}

/**
 * @since 0.0.1
 *
 * Helper function used to internally validate whether or not a chunk is actually fine and safe to handle with the Landmark runtime. Basically validates if this
 * was allocated using the Landmark pipeline or not. This validates the address like as if it is memory referenced by a Chunk as metadata. Basically, memory that
 * would contain user defined information.
 */
inline uint8_t lmk_alloc_validate(void* address) {
    //? Break apart at the seams.
    if (is_undefined(address)) {
        return false;
    }

    // Then continue.
    char* __readable = (char*)address;

    // Then validate it as follows.i
    return lmk_mem_validate((void*)(__readable - sizeof(lmk_Chunk)));
}

/**
 * @since 0.0.1
 *
 * Utility function used to return the address where we expect the metadata for any chunk of memory allocated using the landmark
 * runtime to be found. Does not validate it so the caller is in charge of doing that.
 */
inline lmk_Chunk* lmk_alloc_getChunk(void* address) {
    char* __readable = (char*)address;
    return (lmk_Chunk*)(__readable - sizeof(lmk_Chunk));
}

#endif  // __std_lmk_runtime
