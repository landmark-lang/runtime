#include <lmk/const.h>
#include <unistd.h>
#include <fcntl.h>

int lmk_open(uint8_t* path, int flags, int permissions) {	
#ifdef WIN32
	return open((char*)path, flags);
#else
	return open((char*)path, flags, permissions);
#endif
}

int lmk_close(int __fd) {
	return close(__fd);
}

void lmk_write(int __fd, void* buffer, uint64_t length) {
	write(__fd, buffer, length);
}

void lmk_writeChar(int __fd, uint8_t ch) {
	write(__fd, &ch, 1);
}
