#ifndef SHMANAGER_H
#define SHMANAGER_H

// Shared memory pool: the processes running the same .accel file share its code and constants.
//
//   SHPoolOpen     attach to the pool of this application, waiting for another process that is just filling it
//   SHPoolCreate   create the pool; only one process can win
//   SHAlloc        next block. Every process must request the same blocks, in the same order.
//   SHPoolReady    the application was loaded (or it couldn't be); from now on the pool doesn't change
//   SHPoolFree     detach; the last process removes the pool

#define SH_OPENED         0
#define SH_MISSING        1
#define SH_UNAVAILABLE    2

// every block is aligned. ComputeSharedSize functions must use the same rounding as SHAlloc
#define ARM_ADJUST_SIZE(x) ((((int)(x)) + 7) & ~7)

// key identifies the application, tag the version of its compiled file
int SHPoolOpen(const char *key, const char *tag, void **buffer);
int SHPoolCreate(const char *key, const char *tag, int size, void **buffer);
bool SHPoolReady(bool success);
void SHPoolFree(void *pBuf);

void *SHAlloc(int size);
bool SHIsPooled();
bool SHIsCreated();
// allocated size and needed size (bigger than the allocated size, if the buffer was too small)
void SHPoolUsage(int *allocated, int *needed);
#endif
