#include <lmk/const.h>
#include <stdlib.h>
#include <string.h>

void lmk_table_init(size_t size) {
    if (is_undefined($typeTable)) {
        lmk_runtime_panic($mainThread, __lmk_string_new("Cannot initialize the table before memory is allocated for it.", 62, false));
    }

    $typeTable->capacity = size;
    $typeTable->length = size;
    $typeTable->types = __lmk_chunk_calloc(size, sizeof(lmk_Type));
}

void lmk_table_set(int position, lmk_Type type) {
    //? If the type table is empty...
    if (position >= (int)$typeTable->capacity) {
        lmk_runtime_panic($mainThread, __lmk_string_new("Cannot write this value to the type table because it is out of bounds.", 70, false));
    }

    // Push this up top.
    $typeTable->types[position] = type;
}

lmk_Type lmk_table_initType(const char* alias, int length, int code, size_t size) {
    lmk_Type type = {0};

    // Set the fields aright.
    type.id = code;
    type.name = __lmk_string_new(alias, length, false);
    type.size = size;
    type.annotations = null;
    type.annotationCount = 0;

    // Return this type.
    return type;
}

lmk_Type lmk_table_typeOf(void* addr) {
    //? If this is not safe... return something saying we know so.
    if (!lmk_alloc_validate(addr)) {
        return $typeTable->types[lmk_TypeUnsafeAny];
    }

    // Now, since it is safe...
    size_t typeIndex = lmk_alloc_getChunk(addr)->$type;

    //? Then return the type at this index.
    if (typeIndex >= $typeTable->capacity) {
        lmk_runtime_panic($mainThread, __lmk_string_new("Cannot read this value to the type table because it is out of bounds.", 69, false));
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