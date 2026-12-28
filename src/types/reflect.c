#include <lmk/const.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

typedef struct __lmk_ReflectPropertyCacheEntry {
    const char* name;
    size_t nameLen;
    const lmk_ReflectProperty* property;
} lmk_ReflectPropertyCacheEntry;

typedef struct __lmk_ReflectPropertyCache {
    size_t typeId;
    const lmk_Type* type;
    size_t capacity;
    size_t count;
    lmk_ReflectPropertyCacheEntry* entries;
} lmk_ReflectPropertyCache;

/* The immutable descriptors outlive all threads. Their lazy lookup caches
 * are allocated in the calling loop's static arena and retire with it. */
static _Thread_local lmk_ReflectPropertyCache* $reflectPropertyCaches = null;
static _Thread_local size_t $reflectPropertyCacheCapacity = 0;

static size_t __lmk_reflect_next_pow2(size_t value) {
    size_t out = 1;
    while (out < value) {
        out <<= 1;
    }
    return out;
}

static uint64_t __lmk_reflect_hash_name(const char* name, size_t nameLen) {
    uint64_t hash = 1469598103934665603ULL;
    for (size_t i = 0; i < nameLen; i++) {
        hash ^= (uint8_t)name[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}

static void __lmk_reflect_reset_property_cache(void) {
    if (is_undefined($reflectPropertyCaches)) {
        return;
    }

    for (size_t i = 0; i < $reflectPropertyCacheCapacity; i++) {
        if (is_not_undefined($reflectPropertyCaches[i].entries)) {
            __lmk_chunk_dealloc($reflectPropertyCaches[i].entries);
            $reflectPropertyCaches[i].entries = null;
        }
    }

    __lmk_chunk_dealloc($reflectPropertyCaches);
    $reflectPropertyCaches = null;
    $reflectPropertyCacheCapacity = 0;
}

static lmk_ReflectPropertyCache* __lmk_reflect_get_cache_slot(size_t typeId) {
    if (is_undefined($typeTable) || typeId >= $typeTable->capacity) {
        return null;
    }

    if (is_undefined($reflectPropertyCaches)) {
        $reflectPropertyCacheCapacity = $typeTable->capacity;
        $reflectPropertyCaches = __lmk_chunk_calloc($reflectPropertyCacheCapacity, sizeof(lmk_ReflectPropertyCache));
    }

    return &$reflectPropertyCaches[typeId];
}

static const lmk_Type* __lmk_reflect_resolve_type(const lmk_Type* type) {
    if (is_undefined(type)) {
        return null;
    }

    if (is_not_undefined($typeTable) && type->id < $typeTable->capacity) {
        return &$typeTable->types[type->id];
    }

    return type;
}

static void __lmk_reflect_insert_cached_property(lmk_ReflectPropertyCache* cache,
                                                  const lmk_ReflectProperty* property) {
    if (is_undefined(cache) || is_undefined(property) || cache->capacity == 0) {
        return;
    }

    uint64_t hash = __lmk_reflect_hash_name(property->name, property->nameLen);
    size_t slot = (size_t)(hash & (uint64_t)(cache->capacity - 1));

    while (is_not_undefined(cache->entries[slot].property)) {
        slot = (slot + 1) & (cache->capacity - 1);
    }

    cache->entries[slot].name = property->name;
    cache->entries[slot].nameLen = property->nameLen;
    cache->entries[slot].property = property;
    cache->count++;
}

static const lmk_ReflectProperty* __lmk_reflect_find_cached_property(const lmk_ReflectPropertyCache* cache,
                                                                      const char* name,
                                                                      size_t nameLen) {
    if (is_undefined(cache) || is_undefined(cache->entries) || cache->capacity == 0 || is_undefined(name) || nameLen == 0) {
        return null;
    }

    uint64_t hash = __lmk_reflect_hash_name(name, nameLen);
    size_t slot = (size_t)(hash & (uint64_t)(cache->capacity - 1));

    for (size_t i = 0; i < cache->capacity; i++) {
        const lmk_ReflectPropertyCacheEntry* entry = &cache->entries[slot];
        if (is_undefined(entry->property)) {
            return null;
        }

        if (entry->nameLen == nameLen && memcmp(entry->name, name, nameLen) == 0) {
            return entry->property;
        }

        slot = (slot + 1) & (cache->capacity - 1);
    }

    return null;
}

static const lmk_ReflectProperty* __lmk_reflect_find_property_linear(const lmk_Type* type,
                                                                      const char* name,
                                                                      size_t nameLen) {
    if (is_undefined(type) || is_undefined(name) || nameLen == 0 ||
        is_undefined(type->properties) || type->propertyCount == 0) {
        return null;
    }

    for (size_t i = 0; i < type->propertyCount; i++) {
        const lmk_ReflectProperty* p = &type->properties[i];
        if (p->nameLen == nameLen && memcmp(p->name, name, nameLen) == 0) {
            return p;
        }
    }

    return null;
}

static const lmk_ReflectProperty* __lmk_reflect_find_property(const lmk_Type* type,
                                                               const char* name,
                                                               size_t nameLen) {
    const lmk_Type* resolved = __lmk_reflect_resolve_type(type);
    if (is_undefined(resolved)) {
        return null;
    }

    if (is_not_undefined($typeTable) && resolved->id < $typeTable->capacity) {
        lmk_ReflectPropertyCache* cache = __lmk_reflect_get_cache_slot(resolved->id);
        if (is_not_undefined(cache)) {
            if (cache->type != resolved) {
                if (is_not_undefined(cache->entries)) {
                    __lmk_chunk_dealloc(cache->entries);
                    cache->entries = null;
                }

                cache->type = resolved;
                cache->typeId = resolved->id;
                cache->count = 0;
                size_t desired = resolved->propertyCount == 0 ? 0 : __lmk_reflect_next_pow2(resolved->propertyCount * 2);
                cache->capacity = desired < 8 && desired != 0 ? 8 : desired;
                if (cache->capacity > 0) {
                    cache->entries = __lmk_chunk_calloc(cache->capacity, sizeof(lmk_ReflectPropertyCacheEntry));
                    for (size_t i = 0; i < resolved->propertyCount; i++) {
                        __lmk_reflect_insert_cached_property(cache, &resolved->properties[i]);
                    }
                }
            }

            const lmk_ReflectProperty* property = __lmk_reflect_find_cached_property(cache, name, nameLen);
            if (is_not_undefined(property)) {
                return property;
            }
        }
    }

    return __lmk_reflect_find_property_linear(resolved, name, nameLen);
}

void lmk_table_init(size_t size) {
    if (is_undefined($typeTable)) {
        lmk_runtime_panic($mainThread, __lmk_string_new("Cannot initialize the table before memory is allocated for it.", 62, false));
        return;
    }

    $typeTable->capacity = size;
    $typeTable->length = size;
    $typeTable->types = __lmk_chunk_calloc(size, sizeof(lmk_Type));
    __lmk_reflect_reset_property_cache();
}

void lmk_table_set(int position, lmk_Type type) {
    //? If the type table is empty...
    if (is_undefined($typeTable) || !$typeTable->types || position < 0 || (size_t)position >= $typeTable->capacity) {
        lmk_runtime_panic($mainThread, __lmk_string_new("Cannot write this value to the type table because it is out of bounds.", 70, false));
        return;
    }

    // Push this up top.
    $typeTable->types[position] = type;

    if (is_not_undefined($reflectPropertyCaches) && (size_t)position < $reflectPropertyCacheCapacity) {
        lmk_ReflectPropertyCache* cache = &$reflectPropertyCaches[position];
        if (is_not_undefined(cache->entries)) {
            __lmk_chunk_dealloc(cache->entries);
            cache->entries = null;
        }
        cache->type = null;
        cache->typeId = 0;
        cache->capacity = 0;
        cache->count = 0;
    }
}

lmk_Type lmk_table_initType(const char* alias, int length, int code, size_t size) {
    lmk_Type type = {0};

    // Set the fields aright.
    type.id = code;
    type.name = __lmk_string_new(alias, length, false);
    type.size = size;
    type.annotations = null;
    type.annotationCount = 0;
    type.properties = null;
    type.propertyCount = 0;
    type.methods = null;
    type.methodCount = 0;

    // Return this type.
    return type;
}

lmk_Type lmk_table_typeOf(void* addr) {
    // A native embedding may query a type before generated registration.
    if (!$typeTable || !$typeTable->types || !$typeTable->capacity) return (lmk_Type){0};
    if (!lmk_alloc_validate(addr)) {
        return $typeTable->types[lmk_TypeUnsafeAny];
    }

    // Now, since it is safe...
    size_t typeIndex = lmk_alloc_getChunk(addr)->$type;

    //? Then return the type at this index.
    if (typeIndex >= $typeTable->capacity) {
        lmk_runtime_panic($mainThread, __lmk_string_new("Cannot read this value to the type table because it is out of bounds.", 69, false));
        return $typeTable->types[lmk_TypeUnsafeAny];
    }

    // Just return what we found here then.
    return $typeTable->types[typeIndex];
}

/* ---------------------------------------------------------------------------
 * Runtime Reflection API
 * --------------------------------------------------------------------------- */

lmk_Type lmk_reflect_type_of(void* addr) {
    return lmk_table_typeOf(addr);
}

size_t lmk_reflect_size_of(void* addr) {
    if (!lmk_alloc_validate(addr)) {
        return 0;
    }
    return lmk_alloc_getChunk(addr)->$size;
}

const lmk_Annotation* lmk_reflect_get_annotation(const lmk_Type* type, const char* name, size_t nameLen) {
    if (is_undefined(type) || is_undefined(name) || nameLen == 0) {
        return null;
    }
    if (is_undefined(type->annotations) || type->annotationCount == 0) {
        return null;
    }

    for (size_t i = 0; i < type->annotationCount; i++) {
        const lmk_Annotation* a = &type->annotations[i];
        if (a->nameLen == nameLen && memcmp(a->name, name, nameLen) == 0) {
            return a;
        }
    }
    return null;
}

const lmk_Annotation* lmk_reflect_get_object_annotation(void* addr, const char* name, size_t nameLen) {
    if (!lmk_alloc_validate(addr)) {
        return null;
    }
    lmk_Type type = lmk_reflect_type_of(addr);
    return lmk_reflect_get_annotation(&type, name, nameLen);
}

int lmk_reflect_register_members(int typeId,
                                 const lmk_ReflectProperty* properties,
                                 size_t propertyCount,
                                 const lmk_ReflectMethod* methods,
                                 size_t methodCount) {
    if (is_undefined($typeTable) || typeId < 0 || (size_t)typeId >= $typeTable->capacity) {
        return UV_EINVAL;
    }

    lmk_Type* type = &$typeTable->types[typeId];
    type->properties = properties;
    type->propertyCount = propertyCount;
    type->methods = methods;
    type->methodCount = methodCount;

    if (is_not_undefined($reflectPropertyCaches) && (size_t)typeId < $reflectPropertyCacheCapacity) {
        lmk_ReflectPropertyCache* cache = &$reflectPropertyCaches[typeId];
        if (is_not_undefined(cache->entries)) {
            __lmk_chunk_dealloc(cache->entries);
            cache->entries = null;
        }
        cache->type = null;
        cache->typeId = 0;
        cache->capacity = 0;
        cache->count = 0;
    }

    return 0;
}

size_t lmk_reflect_get_properties(const lmk_Type* type, const lmk_ReflectProperty** outProperties) {
    const lmk_Type* resolved = __lmk_reflect_resolve_type(type);
    if (is_undefined(resolved)) {
        if (is_not_undefined(outProperties)) {
            *outProperties = null;
        }
        return 0;
    }

    if (is_not_undefined(outProperties)) {
        *outProperties = resolved->properties;
    }
    return resolved->propertyCount;
}

size_t lmk_reflect_get_methods(const lmk_Type* type, const lmk_ReflectMethod** outMethods) {
    const lmk_Type* resolved = __lmk_reflect_resolve_type(type);
    if (is_undefined(resolved)) {
        if (is_not_undefined(outMethods)) {
            *outMethods = null;
        }
        return 0;
    }

    if (is_not_undefined(outMethods)) {
        *outMethods = resolved->methods;
    }
    return resolved->methodCount;
}

const lmk_ReflectProperty* lmk_reflect_get_property(const lmk_Type* type, const char* name, size_t nameLen) {
    return __lmk_reflect_find_property(type, name, nameLen);
}

const lmk_ReflectProperty* lmk_reflect_get_property_str(const lmk_Type* type, const char* name) {
    if (is_undefined(name)) {
        return null;
    }
    return lmk_reflect_get_property(type, name, strlen(name));
}

const lmk_ReflectMethod* lmk_reflect_get_method(const lmk_Type* type, const char* name, size_t nameLen) {
    const lmk_Type* resolved = __lmk_reflect_resolve_type(type);
    if (is_undefined(resolved) || is_undefined(name) || nameLen == 0 ||
        is_undefined(resolved->methods) || resolved->methodCount == 0) {
        return null;
    }

    for (size_t i = 0; i < resolved->methodCount; i++) {
        const lmk_ReflectMethod* method = &resolved->methods[i];
        if (method->nameLen == nameLen && memcmp(method->name, name, nameLen) == 0) {
            return method;
        }
    }

    return null;
}

const lmk_ReflectMethod* lmk_reflect_get_method_str(const lmk_Type* type, const char* name) {
    if (is_undefined(name)) {
        return null;
    }
    return lmk_reflect_get_method(type, name, strlen(name));
}

const lmk_Annotation* lmk_reflect_get_property_annotation(const lmk_ReflectProperty* property,
                                                          const char* name,
                                                          size_t nameLen) {
    if (is_undefined(property) || is_undefined(name) || nameLen == 0 ||
        is_undefined(property->annotations) || property->annotationCount == 0) {
        return null;
    }

    for (size_t i = 0; i < property->annotationCount; i++) {
        const lmk_Annotation* a = &property->annotations[i];
        if (a->nameLen == nameLen && memcmp(a->name, name, nameLen) == 0) {
            return a;
        }
    }

    return null;
}

const lmk_Annotation* lmk_reflect_get_method_annotation(const lmk_ReflectMethod* method,
                                                        const char* name,
                                                        size_t nameLen) {
    if (is_undefined(method) || is_undefined(name) || nameLen == 0 ||
        is_undefined(method->annotations) || method->annotationCount == 0) {
        return null;
    }

    for (size_t i = 0; i < method->annotationCount; i++) {
        const lmk_Annotation* a = &method->annotations[i];
        if (a->nameLen == nameLen && memcmp(a->name, name, nameLen) == 0) {
            return a;
        }
    }

    return null;
}

void* lmk_reflect_get_property_ptr(void* instance,
                                   const char* fieldName,
                                   size_t fieldNameLen,
                                   size_t* outSize) {
    if (is_not_undefined(outSize)) {
        *outSize = 0;
    }

    if (!lmk_alloc_validate(instance) || is_undefined(fieldName) || fieldNameLen == 0) {
        return null;
    }

    lmk_Type type = lmk_reflect_type_of(instance);
    const lmk_ReflectProperty* property = lmk_reflect_get_property(&type, fieldName, fieldNameLen);
    if (is_undefined(property)) {
        return null;
    }

    size_t objectSize = lmk_reflect_size_of(instance);
    if (property->offset > objectSize || property->size > objectSize ||
        property->offset > (objectSize - property->size)) {
        return null;
    }

    if (is_not_undefined(outSize)) {
        *outSize = property->size;
    }

    return ((uint8_t*)instance) + property->offset;
}

int lmk_reflect_get_property_value(void* instance,
                                   const char* fieldName,
                                   size_t fieldNameLen,
                                   void* outValue,
                                   size_t outSize) {
    if (is_undefined(outValue)) {
        return UV_EINVAL;
    }

    size_t propertySize = 0;
    void* propertyPtr = lmk_reflect_get_property_ptr(instance, fieldName, fieldNameLen, &propertySize);
    if (is_undefined(propertyPtr)) {
        return UV_ENOENT;
    }

    if (outSize < propertySize) {
        return UV_ENOBUFS;
    }

    memcpy(outValue, propertyPtr, propertySize);
    return 0;
}

int lmk_reflect_set_property_value(void* instance,
                                   const char* fieldName,
                                   size_t fieldNameLen,
                                   const void* value,
                                   size_t valueSize) {
    if (is_undefined(value)) {
        return UV_EINVAL;
    }

    size_t propertySize = 0;
    void* propertyPtr = lmk_reflect_get_property_ptr(instance, fieldName, fieldNameLen, &propertySize);
    if (is_undefined(propertyPtr)) {
        return UV_ENOENT;
    }

    if (valueSize != propertySize) {
        return UV_EINVAL;
    }

    memcpy(propertyPtr, value, propertySize);
    return 0;
}

void* lmk_reflect_invoke_method(void* instance,
                                const char* methodName,
                                size_t methodNameLen,
                                lmk_Context parentContext,
                                size_t argCount,
                                void** args,
                                int* outStatus) {
    if (is_not_undefined(outStatus)) {
        *outStatus = 0;
    }

    if (!lmk_alloc_validate(instance) || is_undefined(methodName) || methodNameLen == 0) {
        if (is_not_undefined(outStatus)) {
            *outStatus = UV_EINVAL;
        }
        return null;
    }

    lmk_Type type = lmk_reflect_type_of(instance);
    const lmk_ReflectMethod* method = lmk_reflect_get_method(&type, methodName, methodNameLen);
    if (is_undefined(method) || is_undefined(method->frame)) {
        if (is_not_undefined(outStatus)) {
            *outStatus = UV_ENOENT;
        }
        return null;
    }

    if (argCount > 8) {
        if (is_not_undefined(outStatus)) {
            *outStatus = UV_E2BIG;
        }
        return null;
    }

    if (argCount > 0 && is_undefined(args)) {
        if (is_not_undefined(outStatus)) {
            *outStatus = UV_EINVAL;
        }
        return null;
    }

    void* a0 = argCount > 0 ? args[0] : null;
    void* a1 = argCount > 1 ? args[1] : null;
    void* a2 = argCount > 2 ? args[2] : null;
    void* a3 = argCount > 3 ? args[3] : null;
    void* a4 = argCount > 4 ? args[4] : null;
    void* a5 = argCount > 5 ? args[5] : null;
    void* a6 = argCount > 6 ? args[6] : null;
    void* a7 = argCount > 7 ? args[7] : null;

    switch (argCount) {
    case 0:
        return method->frame(instance, parentContext);
    case 1:
        return method->frame(instance, parentContext, a0);
    case 2:
        return method->frame(instance, parentContext, a0, a1);
    case 3:
        return method->frame(instance, parentContext, a0, a1, a2);
    case 4:
        return method->frame(instance, parentContext, a0, a1, a2, a3);
    case 5:
        return method->frame(instance, parentContext, a0, a1, a2, a3, a4);
    case 6:
        return method->frame(instance, parentContext, a0, a1, a2, a3, a4, a5);
    case 7:
        return method->frame(instance, parentContext, a0, a1, a2, a3, a4, a5, a6);
    case 8:
        return method->frame(instance, parentContext, a0, a1, a2, a3, a4, a5, a6, a7);
    default:
        if (is_not_undefined(outStatus)) {
            *outStatus = UV_E2BIG;
        }
        return null;
    }
}

void* lmk_reflect_invoke_method_str(void* instance,
                                    const char* methodName,
                                    lmk_Context parentContext,
                                    size_t argCount,
                                    void** args,
                                    int* outStatus) {
    if (is_undefined(methodName)) {
        if (is_not_undefined(outStatus)) {
            *outStatus = UV_EINVAL;
        }
        return null;
    }

    return lmk_reflect_invoke_method(instance, methodName, strlen(methodName), parentContext, argCount, args, outStatus);
}
