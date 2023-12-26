#include <lmk/const.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

#ifndef WIN32
#include <pthread.h>
// In this region I'd have preferred us to keep a map of locks for every file that is currently open.
#endif

int lmk_open(uint8_t* path, int flags, int permissions, int* errorCode) {	
	// First, clear the error number.
	errno = 0;
#ifdef WIN32
	return open((char*)path, flags);
#else
	(020000000 | __O_DIRECTORY);
	int result = open((char*)path, flags, permissions);

	// Set this right.
	*errorCode = errno;

	// This is fair.
	return result;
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

int64_t lmk_readFile(int __fd, void* dest, int64_t size) {
	return read(__fd, dest, size);
}
