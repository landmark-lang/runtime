#include <lmk/const.h>

lmk_String* __lmk_string_new(const char* data, size_t length, uint8_t growable) {
    return lmk_string_new(__static, (char*)data, length, growable);
}

void __lmk_string_destroy(lmk_String* string) {
    lmk_string_destroy(__static, string);
}