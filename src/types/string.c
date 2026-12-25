#include <lmk/const.h>
#include <string.h>

lmk_String* lmk_string_new(lmk_Lifetime* lifetime, char* data, size_t length, uint8_t growable) {
    if (length == SIZE_MAX || (growable && length > (SIZE_MAX - 33) / 2)) abort();
    lmk_String* string = lmk_chunk_alloc(lifetime, sizeof(lmk_String), lmk_TypeString);
    string->length = 0;
    string->capacity = length + 1;
    string->data = null;

    //? If this string is growable...
    if (growable) {
        string->capacity += length + 32;
    }

    //? If there is some space that can be used here.
    string->data = lmk_chunk_alloc(lifetime, string->capacity, lmk_TypeByte);

    //? If the data that was passed here was good.
    if (is_not_undefined(data)) {
        string->length = length;
        memcpy(string->data, data, length);
    }

    // Return this string.
    return string;
}

void lmk_string_destroy(lmk_Lifetime* lifetime, lmk_String* string) {
    if (is_undefined(string)) {
        return;
    }

    lmk_chunk_dealloc(lifetime, string->data);
    lmk_chunk_dealloc(lifetime, string);
}