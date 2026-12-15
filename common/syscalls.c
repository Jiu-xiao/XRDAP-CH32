#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/types.h>

extern char _heap_start;  // Heap region start from linker script.
extern char _heap_end;    // Heap region end from linker script.

static char* g_heap_curr = NULL;

caddr_t _sbrk(int incr)
{
  char* prev_heap_curr;
  char* heap_limit = &_heap_end;

  if (g_heap_curr == NULL)
  {
    g_heap_curr = &_heap_start;
  }

  prev_heap_curr = g_heap_curr;

  if (incr > 0 && (g_heap_curr + incr) > heap_limit)
  {
    errno = ENOMEM;
    return (caddr_t)-1;
  }

  g_heap_curr += incr;
  return (caddr_t)prev_heap_curr;
}

uint32_t XrDapFreeHeapBytes(void)
{
  const char* curr = g_heap_curr != NULL ? g_heap_curr : &_heap_start;
  if (curr >= &_heap_end)
  {
    return 0U;
  }
  return (uint32_t)(&_heap_end - curr);
}

int _close(int fd)
{
  (void)fd;
  errno = ENOSYS;
  return -1;
}

int _fstat(int fd, struct stat* st)
{
  (void)fd;
  if (st != NULL)
  {
    st->st_mode = S_IFCHR;
  }
  return 0;
}

int _isatty(int fd)
{
  (void)fd;
  return 1;
}

int _lseek(int fd, int ptr, int dir)
{
  (void)fd;
  (void)ptr;
  (void)dir;
  return 0;
}

int _read(int fd, void* ptr, size_t len)
{
  (void)fd;
  (void)ptr;
  (void)len;
  errno = ENOSYS;
  return -1;
}

int _write(int fd, const void* ptr, size_t len)
{
  (void)fd;
  (void)ptr;
  (void)len;
  return (int)len;
}

int _kill(int pid, int sig)
{
  (void)pid;
  (void)sig;
  errno = ENOSYS;
  return -1;
}

int _getpid(void) { return 1; }

int _getentropy(void* buffer, size_t length)
{
  (void)buffer;
  (void)length;
  errno = ENOSYS;
  return -1;
}
