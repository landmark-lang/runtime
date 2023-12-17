#include <lmk/const.h>
#include <unistd.h>

#ifndef WIN32
#include <pthread.h>
#endif

#define LMK_STDIN		(STDIN_FILENO)
#define LMK_STDOUT		(STDOUT_FILENO)
#define LMK_STDERR		(STDERR_FILENO)
#define LMK_STDWARN		(STDOUT_FILENO)
#define LMK_STDINFO		(STDOUT_FILENO)
#define LMK_STDEXEC		(STDOUT_FILENO)

static int lmk_stdin 	= LMK_STDIN;
static int lmk_stdout 	= LMK_STDOUT;
static int lmk_stderr 	= LMK_STDERR;
static int lmk_stdwarn 	= LMK_STDWARN;
static int lmk_stdinfo 	= LMK_STDINFO;
static int lmk_stdexec 	= LMK_STDEXEC;

#ifndef WIN32
static pthread_mutex_t lmk_lock_stdout	= PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t lmk_lock_stderr	= PTHREAD_MUTEX_INITIALIZER;
#endif

uint8_t lmk_read_stdin() {
	// Prep the character.
	uint8_t ch;

	// Read this character into from standard input.
	read(lmk_stdin, &ch, 1);

	// Return the character.
	return ch;
}

void lmk_print_out(void* buffer, uint64_t length, uint8_t newline) {
#ifndef WIN32
	// First, lock the standard output stream.
	pthread_mutex_lock(&lmk_lock_stdout);
#endif

	// Write the actual contents here.
	write(lmk_stdout, buffer, length);

	//? If this is to be terminated with a newline, write it as such.
	if(newline)
		write(lmk_stdout, "\n", 1);

#ifndef WIN32
	// Finally, unlock this mutex.
	pthread_mutex_unlock(&lmk_lock_stdout);
#endif
}

void lmk_print_err(void* buffer, uint64_t length, uint8_t newline) {
#ifndef WIN32
	// First, lock the standard output stream.
	pthread_mutex_lock(&lmk_lock_stderr);
#endif

	//? If this is writing to the console...
	if(lmk_stderr == LMK_STDERR)
		write(lmk_stderr, "❌  \e[31mError: ", 17);

	// Write the actual contents here.
	write(lmk_stderr, buffer, length);

	//? If this is to be terminated with a newline, write it as such.
	if(newline)
		write(lmk_stderr, "\n", 1);

	//? If this is writing to the console...
	if(lmk_stderr == LMK_STDERR)
		write(lmk_stderr, "\e[0m", 4);

#ifndef WIN32
	// Finally, unlock this mutex.
	pthread_mutex_unlock(&lmk_lock_stderr);
#endif
}

void lmk_print_info(void* buffer, uint64_t length, uint8_t newline) {
#ifndef WIN32
	// First, lock the standard output stream.
	pthread_mutex_lock(&lmk_lock_stdout);
#endif

	//? If this is writing to the console...
	if(lmk_stdinfo == LMK_STDINFO)
		write(lmk_stdinfo, "\e[34m🛈 Info: ", 17);

	// Write the actual contents here.
	write(lmk_stdinfo, buffer, length);

	//? If this is to be terminated with a newline, write it as such.
	if(newline)
		write(lmk_stdinfo, "\n", 1);

	//? If this is writing to the console...
	if(lmk_stdinfo == LMK_STDINFO)
		write(lmk_stdinfo, "\e[0m", 4);

#ifndef WIN32
	// Finally, unlock this mutex.
	pthread_mutex_unlock(&lmk_lock_stdout);
#endif
}

void lmk_print_warn(void* buffer, uint64_t length, uint8_t newline) {
#ifndef WIN32
	// First, lock the standard output stream.
	pthread_mutex_lock(&lmk_lock_stdout);
#endif

	//? If this is writing to the console...
	if(lmk_stdwarn == LMK_STDWARN)
		write(lmk_stdwarn, "⚠️  \e[33mWarning: ", 22);

	// Write the actual contents here.
	write(lmk_stdwarn, buffer, length);

	//? If this is to be terminated with a newline, write it as such.
	if(newline)
		write(lmk_stdwarn, "\n", 1);

	//? If this is writing to the console...
	if(lmk_stdwarn == LMK_STDWARN)
		write(lmk_stdwarn, "\e[0m", 4);

#ifndef WIN32
	// Finally, unlock this mutex.
	pthread_mutex_unlock(&lmk_lock_stdout);
#endif
}

void lmk_print_exec(void* buffer, uint64_t length, uint8_t newline) {
#ifndef WIN32
	// First, lock the standard output stream.
	pthread_mutex_lock(&lmk_lock_stdout);
#endif

	//? If this is writing to the console...
	if(lmk_stdexec == LMK_STDEXEC)
		write(lmk_stdexec, "✅  \e[32mFinished: ", 20);

	// Write the actual contents here.
	write(lmk_stdexec, buffer, length);

	//? If this is to be terminated with a newline, write it as such.
	if(newline)
		write(lmk_stdexec, "\n", 1);

	//? If this is writing to the console...
	if(lmk_stdexec == LMK_STDEXEC)
		write(lmk_stdexec, "\e[0m", 4);

#ifndef WIN32
	// Finally, unlock this mutex.
	pthread_mutex_unlock(&lmk_lock_stdout);
#endif
}
