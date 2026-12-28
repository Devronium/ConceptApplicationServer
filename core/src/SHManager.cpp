#include "SHManager.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>

#ifdef _WIN32
 #include <windows.h>
#else
 #include <sys/types.h>
 #include <sys/ipc.h>
 #include <sys/shm.h>
 #include <unistd.h>
 #include <signal.h>
 #include <errno.h>
#endif

#define SH_POOL_MAGIC      0x43505332

// 0 is a segment just created by the system
#define SH_STATE_LOADING   1
#define SH_STATE_READY     2
#define SH_STATE_FAILED    3

// how much to wait for the process that fills the pool
#define SH_WAIT_STEP_MS    5
#define SH_WAIT_MAX_MS     15000
// a creator that is not attached to its own segment after this time is gone
#define SH_WAIT_ORPHAN_MS  1000

struct SHPoolHeader {
    volatile int state;
    unsigned int magic;
    int          size;
    int          used;
    int          creator;
    int          reserved;
    uint64_t     key;
    uint64_t     tag;
    // the blocks start aligned to 64 bytes
    char         padding [16];
};

#ifdef _WIN32
static HANDLE hMasterFileMapping = 0;
#else
static int    hMasterFileMapping = -1;
#endif

static SHPoolHeader *pool     = 0;
static char         *top_ptr  = 0;
static char         *end_ptr  = 0;
static bool         is_created = false;
static bool         is_loading = false;
static bool         is_failed  = false;
static int          needed_size = 0;

static uint64_t SHHash(const char *str, uint64_t hash) {
    // FNV-1a
    while (*str) {
        hash ^= (unsigned char)*str++;
        hash *= (((uint64_t)0x100) << 32) | 0x000001B3;
    }
    return hash;
}

#define SH_HASH_START      ((((uint64_t)0xCBF29CE4) << 32) | 0x84222325)

static void SHKeys(const char *key, const char *tag, uint64_t& hkey, uint64_t& htag) {
    char buffer [64];

#ifdef _WIN32
    int user = 0;
#else
    // the users don't share memory between them
    int user = (int)geteuid();
#endif
    sprintf(buffer, "%i:%i:", user, (int)sizeof(void *));
    hkey = SHHash(key, SHHash(buffer, SH_HASH_START));
    // the structures may differ between two versions of the interpreter
    htag = SHHash(tag, SHHash(__DATE__ " " __TIME__ ":", SH_HASH_START));
}

static int SHGetState(SHPoolHeader *header) {
#ifdef _WIN32
    return (int)InterlockedCompareExchange((volatile LONG *)&header->state, 0, 0);
#else
    int state = header->state;
    __sync_synchronize();
    return state;
#endif
}

static void SHSetState(SHPoolHeader *header, int state) {
#ifdef _WIN32
    InterlockedExchange((volatile LONG *)&header->state, state);
#else
    __sync_synchronize();
    header->state = state;
    __sync_synchronize();
#endif
}

static void SHSetPool(SHPoolHeader *header, bool created) {
    pool       = header;
    top_ptr    = (char *)header + sizeof(SHPoolHeader);
    end_ptr    = top_ptr + header->size;
    is_created = created;
    is_loading = true;
    is_failed  = false;
    needed_size = 0;
}

static void SHInitHeader(SHPoolHeader *header, int size, uint64_t hkey, uint64_t htag) {
    header->magic = SH_POOL_MAGIC;
    header->size  = size;
    header->used  = 0;
    header->key   = hkey;
    header->tag   = htag;
#ifdef _WIN32
    header->creator = (int)GetCurrentProcessId();
#else
    header->creator = (int)getpid();
#endif
    SHSetState(header, SH_STATE_LOADING);
}

bool SHIsCreated() {
    return is_created;
}

bool SHIsPooled() {
    return pool != 0;
}

void SHPoolUsage(int *allocated, int *needed) {
    *allocated = pool ? pool->size : 0;
    *needed    = needed_size;
}

void *SHAlloc(int size) {
    if (!pool)
        return 0;

    size = ARM_ADJUST_SIZE(size);
    if (is_loading)
        needed_size += size;
    if ((is_loading) && (size >= 0) && (size <= end_ptr - top_ptr)) {
        char *ptr = top_ptr;
        top_ptr += size;
        // a new segment is already filled with 0
        return ptr;
    }
    // no more space: this process can continue, but the pool cannot be used by the others
    if (is_loading)
        is_failed = true;
    return calloc(1, size > 0 ? size : 1);
}

#ifdef _WIN32
static void SHName(char *name, uint64_t hkey, uint64_t htag) {
    // a file mapping cannot be removed while in use, so every version has its own name
    sprintf(name, "ConceptPool.%08x%08x.%08x%08x", (unsigned int)(hkey >> 32), (unsigned int)hkey, (unsigned int)(htag >> 32), (unsigned int)htag);
}

static bool SHIsRunning(int pid) {
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
    if (!process)
        return GetLastError() == ERROR_ACCESS_DENIED;
    bool running = (WaitForSingleObject(process, 0) == WAIT_TIMEOUT);
    CloseHandle(process);
    return running;
}

int SHPoolOpen(const char *key, const char *tag, void **buffer) {
    uint64_t hkey;
    uint64_t htag;
    char     name [64];

    *buffer = 0;
    SHKeys(key, tag, hkey, htag);
    SHName(name, hkey, htag);

    HANDLE hFileMapping = OpenFileMappingA(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name);
    if (!hFileMapping)
        return (GetLastError() == ERROR_FILE_NOT_FOUND) ? SH_MISSING : SH_UNAVAILABLE;

    SHPoolHeader *header = (SHPoolHeader *)MapViewOfFile(hFileMapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0);
    if (header) {
        for (int waited = 0; waited < SH_WAIT_MAX_MS; waited += SH_WAIT_STEP_MS) {
            int state = SHGetState(header);
            if (state == SH_STATE_READY) {
                if ((header->magic != SH_POOL_MAGIC) || (header->key != hkey) || (header->tag != htag))
                    break;
                hMasterFileMapping = hFileMapping;
                SHSetPool(header, false);
                *buffer = header;
                return SH_OPENED;
            }
            if (state == SH_STATE_FAILED)
                break;
            if (state == SH_STATE_LOADING) {
                if (!SHIsRunning(header->creator))
                    break;
            } else
            if (waited >= SH_WAIT_ORPHAN_MS)
                break;
            Sleep(SH_WAIT_STEP_MS);
        }
        UnmapViewOfFile(header);
    }
    CloseHandle(hFileMapping);
    return SH_UNAVAILABLE;
}

int SHPoolCreate(const char *key, const char *tag, int size, void **buffer) {
    uint64_t hkey;
    uint64_t htag;
    char     name [64];

    *buffer = 0;
    if (size <= 0)
        return SH_UNAVAILABLE;
    size = ARM_ADJUST_SIZE(size);
    SHKeys(key, tag, hkey, htag);
    SHName(name, hkey, htag);

    HANDLE hFileMapping = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, (DWORD)(size + sizeof(SHPoolHeader)), name);
    if (!hFileMapping)
        return SH_UNAVAILABLE;

    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        // somebody else was faster
        CloseHandle(hFileMapping);
        return SH_MISSING;
    }

    SHPoolHeader *header = (SHPoolHeader *)MapViewOfFile(hFileMapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0);
    if (!header) {
        CloseHandle(hFileMapping);
        return SH_UNAVAILABLE;
    }

    SHInitHeader(header, size, hkey, htag);
    hMasterFileMapping = hFileMapping;
    SHSetPool(header, true);
    *buffer = header;
    return SH_OPENED;
}

static void SHDetach() {
    UnmapViewOfFile(pool);
    CloseHandle(hMasterFileMapping);
    hMasterFileMapping = 0;
}

#else
static key_t SHKey(uint64_t hkey) {
    // ftok needs an existing file and uses only a part of its inode
    key_t key = (key_t)(uint32_t)(hkey ^ (hkey >> 32));

    if ((key == IPC_PRIVATE) || (key == (key_t)-1))
        key = 0x43505332;
    return key;
}

int SHPoolOpen(const char *key, const char *tag, void **buffer) {
    uint64_t hkey;
    uint64_t htag;

    *buffer = 0;
    SHKeys(key, tag, hkey, htag);
    key_t m_key = SHKey(hkey);

    for (int waited = 0; waited < SH_WAIT_MAX_MS; waited += SH_WAIT_STEP_MS) {
        int id = shmget(m_key, 0, 0);
        if (id == -1) {
            if (errno == ENOENT)
                return SH_MISSING;
            return SH_UNAVAILABLE;
        }

        struct shmid_ds info;
        if (shmctl(id, IPC_STAT, &info) == -1) {
            // removed in the meantime
            if ((errno == EIDRM) || (errno == EINVAL))
                continue;
            return SH_UNAVAILABLE;
        }

        // code will be executed from here: accept only what was created by the same user
        if ((info.shm_perm.uid != geteuid()) || (info.shm_perm.cuid != geteuid()) || (info.shm_segsz < sizeof(SHPoolHeader)))
            return SH_UNAVAILABLE;

        SHPoolHeader *header = (SHPoolHeader *)shmat(id, 0, 0);
        if (header == (SHPoolHeader *)-1) {
            if ((errno == EIDRM) || (errno == EINVAL))
                continue;
            return SH_UNAVAILABLE;
        }

        int  state  = SHGetState(header);
        bool remove = false;
        if (state) {
            if ((header->magic != SH_POOL_MAGIC) || (header->key != hkey)) {
                // another application, same key (very unlikely)
                shmdt(header);
                return SH_UNAVAILABLE;
            }
            // recompiled application. The processes already attached will keep the old version until they end.
            if (header->tag != htag)
                remove = true;
        }

        if (!remove) {
            if (state == SH_STATE_READY) {
                if ((header->size < 0) || (header->size + sizeof(SHPoolHeader) > info.shm_segsz)) {
                    shmdt(header);
                    return SH_UNAVAILABLE;
                }
                hMasterFileMapping = id;
                SHSetPool(header, false);
                *buffer = header;
                return SH_OPENED;
            }

            if (state == SH_STATE_FAILED) {
                if (info.shm_nattch) {
                    shmdt(header);
                    return SH_UNAVAILABLE;
                }
                remove = true;
            } else
            // the process that was filling it is gone ?
            if ((info.shm_cpid == getpid()) || ((kill(info.shm_cpid, 0) == -1) && (errno == ESRCH)))
                remove = (state != 0) || (!info.shm_nattch);
            else
            if ((!info.shm_nattch) && (waited >= SH_WAIT_ORPHAN_MS))
                remove = true;
        }

        shmdt(header);
        if (remove) {
            shmctl(id, IPC_RMID, NULL);
            return SH_MISSING;
        }
        usleep(SH_WAIT_STEP_MS * 1000);
    }
    return SH_UNAVAILABLE;
}

int SHPoolCreate(const char *key, const char *tag, int size, void **buffer) {
    uint64_t hkey;
    uint64_t htag;

    *buffer = 0;
    if (size <= 0)
        return SH_UNAVAILABLE;
    size = ARM_ADJUST_SIZE(size);
    SHKeys(key, tag, hkey, htag);

    // exclusive: only one process can create it
    int id = shmget(SHKey(hkey), (size_t)size + sizeof(SHPoolHeader), IPC_CREAT | IPC_EXCL | 0600);
    if (id == -1)
        return (errno == EEXIST) ? SH_MISSING : SH_UNAVAILABLE;

    SHPoolHeader *header = (SHPoolHeader *)shmat(id, 0, 0);
    if (header == (SHPoolHeader *)-1) {
        shmctl(id, IPC_RMID, NULL);
        return SH_UNAVAILABLE;
    }

    SHInitHeader(header, size, hkey, htag);
    hMasterFileMapping = id;
    SHSetPool(header, true);
    *buffer = header;
    return SH_OPENED;
}

static void SHDetach() {
    shmdt(pool);

    struct shmid_ds info;
    if ((shmctl(hMasterFileMapping, IPC_STAT, &info) != -1) && (!info.shm_nattch))
        shmctl(hMasterFileMapping, IPC_RMID, NULL);
    hMasterFileMapping = -1;
}
#endif

bool SHPoolReady(bool success) {
    if ((!pool) || (!is_loading))
        return true;

    int used = (int)(top_ptr - ((char *)pool + sizeof(SHPoolHeader)));
    is_loading = false;
    if (is_created) {
        pool->used = used;
        SHSetState(pool, (success) && (!is_failed) ? SH_STATE_READY : SH_STATE_FAILED);
        return true;
    }
    // must be exactly the same blocks
    return (!success) || ((!is_failed) && (pool->used == used));
}

void SHPoolFree(void *pBuf) {
    if ((!pool) || (pBuf != pool))
        return;

    SHPoolReady(false);
    SHDetach();
    pool       = 0;
    top_ptr    = 0;
    end_ptr    = 0;
    is_created = false;
}
