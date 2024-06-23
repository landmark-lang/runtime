#include <lmk/const.h>
#include <stdlib.h>
#include <string.h>

void lmk_table_init(size_t size) {
    if (is_undefined($typeTable)) {
        lmk_runtime_panic(mainIsolate, (uint8_t*)"Cannot initialize the table before memory is allocated for it.", 62);
    }

    $typeTable->capacity = size;
    $typeTable->length = size;
    $typeTable->types = __lmk_chunk_calloc(size, sizeof(lmk_Type));
}

void lmk_table_set(int position, lmk_Type type) {
    //? If the type table is empty...
    if (position >= $typeTable->capacity) {
        lmk_runtime_panic(mainIsolate, (uint8_t*)"Cannot write this value to the type table because it is out of bounds.", 70);
    }

    // Push this up top.
    $typeTable->types[position] = type;
}

lmk_Type lmk_table_initType(const char* alias, int length, int code) {
    lmk_Type type = {0};

    // Set the fields aright.
    type.id = code;
    type.length = length;
    type.name = (char*)alias;

    // Return this type.
    return type;
}

lmk_Type lmk_table_typeOf(void* addr) {
    //? If this is not safe... return something saying we know so.
    if (!lmk_alloc_validate(addr)) {
        return (lmk_Type){
            .id = -1,
            .length = 10,
            .name = "unsafe Any",
            .size = sizeof(char*),
        };
    }

    // Now, since it is safe...
    size_t typeIndex = lmk_alloc_getChunk(addr)->$type;

    //? Then return the type at this index.
    if (typeIndex >= $typeTable->capacity) {
        lmk_runtime_panic(mainIsolate, (uint8_t*)"Cannot read this value to the type table because it is out of bounds.", 69);
    }

    // Just return what we found here then.
    return $typeTable->types[typeIndex];
}