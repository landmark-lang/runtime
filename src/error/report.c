#include <lmk/const.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>

extern void lmk_print_err(void* err, uint64_t length, uint8_t newline);

void lmk_runtime_trap() {
	*((int*)0x0BAD) = 11;
}

void lmk_runtime_panic(uint8_t* error) {
	char buffer[4096];
	uint64_t written = snprintf(buffer, 4096, "❗  \e[31mRuntime Error: %s\e[0m", (char*)error);
	lmk_print_err(buffer, written, true);
	lmk_runtime_trap();
	exit(-1);
}
