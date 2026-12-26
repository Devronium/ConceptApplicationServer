#include "stdlibrary.h"
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#ifdef _WIN32
#include <errno.h>
#include <sys/stat.h>
#include <dir.h>

// DLL Entry Point ... nothing ...
int WINAPI DllEntryPoint(HINSTANCE hinst, unsigned long reason, void *lpReserved) {
    return 1;
}
#else
#include <unistd.h>
#include <sys/stat.h>
#endif
//-----------------------------------------------------------------------------------
float *GetFloatList(void *arr, INVOKE_CALL _Invoke) {
    void    *newpData = 0;
    float   *ret      = 0;

    int count = _Invoke(INVOKE_GET_ARRAY_COUNT, arr);

    ret        = new float[count + 1];
    ret[count] = 0;

    for (int i = 0; i < count; i++) {
        _Invoke(INVOKE_ARRAY_VARIABLE, arr, i, &newpData);
        if (newpData) {
            char    *szData;
            INTEGER type;
            NUMBER  nData;

            _Invoke(INVOKE_GET_VARIABLE, newpData, &type, &szData, &nData);
            if (type == VARIABLE_STRING) {
                ret[i] = 0;
            } else
                ret[i] = nData;
        }
    }
    return ret;
}

//-----------------------------------------------------//
char **GetCharList(void *arr, INVOKE_CALL _Invoke) {
    void    *newpData = 0;
    char    **ret     = 0;

    int count = _Invoke(INVOKE_GET_ARRAY_COUNT, arr);

    ret        = new char * [count + 1];
    ret[count] = 0;

    for (int i = 0; i < count; i++) {
        _Invoke(INVOKE_ARRAY_VARIABLE, arr, i, &newpData);
        if (newpData) {
            char    *szData;
            INTEGER type;
            NUMBER  nData;

            _Invoke(INVOKE_GET_VARIABLE, newpData, &type, &szData, &nData);
            if (type == VARIABLE_STRING) {
                ret[i] = szData;
            } else
                ret[i] = 0;
        }
    }
    return ret;
}

//-----------------------------------------------------//
int *GetIntList(void *arr, INVOKE_CALL _Invoke) {
    void    *newpData = 0;
    int     *ret      = 0;

    int count = _Invoke(INVOKE_GET_ARRAY_COUNT, arr);

    ret        = new int[count + 1];
    ret[count] = 0;

    for (int i = 0; i < count; i++) {
        _Invoke(INVOKE_ARRAY_VARIABLE, arr, i, &newpData);
        if (newpData) {
            char    *szData;
            INTEGER type;
            NUMBER  nData;

            _Invoke(INVOKE_GET_VARIABLE, newpData, &type, &szData, &nData);
            if (type == VARIABLE_STRING) {
                ret[i] = 0;
            } else
                ret[i] = (int)nData;
        }
    }
    return ret;
}

//-----------------------------------------------------//
double *GetDoubleList(void *arr, INVOKE_CALL _Invoke) {
    void    *newpData = 0;
    double  *ret      = 0;

    int count = _Invoke(INVOKE_GET_ARRAY_COUNT, arr);

    ret        = new double[count + 1];
    ret[count] = 0;

    for (int i = 0; i < count; i++) {
        _Invoke(INVOKE_ARRAY_VARIABLE, arr, i, &newpData);
        if (newpData) {
            char    *szData;
            INTEGER type;
            NUMBER  nData;

            _Invoke(INVOKE_GET_VARIABLE, newpData, &type, &szData, &nData);
            if (type == VARIABLE_STRING) {
                ret[i] = 0;
            } else
                ret[i] = nData;
        }
    }
    return ret;
}

//-----------------------------------------------------//
bool *GetBoolList(void *arr, INVOKE_CALL _Invoke) {
    void    *newpData = 0;
    bool    *ret      = 0;

    int count = _Invoke(INVOKE_GET_ARRAY_COUNT, arr);

    ret        = new bool[count + 1];
    ret[count] = 0;

    for (int i = 0; i < count; i++) {
        _Invoke(INVOKE_ARRAY_VARIABLE, arr, i, &newpData);
        if (newpData) {
            char    *szData;
            INTEGER type;
            NUMBER  nData;

            _Invoke(INVOKE_GET_VARIABLE, newpData, &type, &szData, &nData);
            if (type == VARIABLE_STRING) {
                ret[i] = 0;
            } else
                ret[i] = (bool)nData;
        }
    }
    return ret;
}
//-----------------------------------------------------//
#ifdef _WIN32
char *realpath(const char *path, char resolved_path[PATH_MAX]) {
    char *return_path = 0;

    if (path) {
        if (resolved_path) {
            return_path = resolved_path;
        } else {
            return_path = (char *)malloc(PATH_MAX); 
        }

        if (return_path) {
            //This is a Win32 API function similar to what realpath() is supposed to do
            size_t size = GetFullPathNameA(path, PATH_MAX, return_path, 0);

            //GetFullPathNameA() returns a size larger than buffer if buffer is too small
            if (size > PATH_MAX) {
                if (return_path != resolved_path) {
                    size_t new_size;
                    
                    free(return_path);
                    return_path = (char *)malloc(size);

                    if (return_path) {
                        new_size = GetFullPathNameA(path, size, return_path, 0); //Try again

                        if (new_size > size) {
                            free(return_path);
                            return_path = 0;
                            errno = ENAMETOOLONG;
                        } else {
                            size = new_size;
                        }
                    } else {
                        errno = EINVAL;
                    }    
                } else {
                    return_path = 0;
                    errno = ENAMETOOLONG;
                }
            }

            if (!size)  {
                if (return_path != resolved_path)
                    free(return_path);
                
                return_path = 0;

                //Convert MS errors into standard errors
                switch (GetLastError()) {
                    case ERROR_FILE_NOT_FOUND:
                        errno = ENOENT;
                        break;

                    case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_DRIVE:
                        errno = ENOTDIR;
                        break;

                    case ERROR_ACCESS_DENIED:
                        errno = EACCES;
                        break;
                    
                    default: //Unknown Error
                        errno = EIO;
                        break;
                }
            }

            //If we get to here with a valid return_path, we're still doing good
            if (return_path) {
                struct stat stat_buffer;

                //Make sure path exists, stat() returns 0 on success
                if (stat(return_path, &stat_buffer))  {
                    if (return_path != resolved_path)
                        free(return_path);
                
                    return_path = 0;
                }
            }
        } else {
            errno = EINVAL;
        }
    } else {
        errno = EINVAL;
    }

    return return_path;
}
#endif
//-----------------------------------------------------------------------------------
int IsSandBoxed(INVOKE_CALL Invoke, void *HANDLER) {
    int is_sandbox = Invoke(INVOKE_IS_SANDBOX, HANDLER);
    if (is_sandbox == 1)
        return 1;
    return 0;
}
//-----------------------------------------------------------------------------------
// 1 if full_path (already resolved by realpath) is under sandboxed_path (that ends with a path separator)
static int InSandBox(const char *full_path, const char *sandboxed_path) {
    int len = strlen(sandboxed_path);
    if (len <= 0)
        return 0;
    if (!strncmp(full_path, sandboxed_path, len))
        return 1;
#ifdef _WIN32
    // support mix of / and \ paths
    if ((!strncmp(full_path, sandboxed_path, len - 1)) && ((full_path[len - 1] == '/') || (full_path[len - 1] == '\\')))
        return 1;
#endif
    return 0;
}
//-----------------------------------------------------------------------------------
static int IsAbsolutePath(const char *path) {
    if (path[0] == '/')
        return 1;
#ifdef _WIN32
    if ((path[0] == '\\') || ((path[0]) && (path[1] == ':')))
        return 1;
#endif
    return 0;
}
//-----------------------------------------------------------------------------------
// the real path of full_name when it is under sandboxed_path, NULL otherwise. With allow_new, the last name may be missing (a
// file that will be created), but its directory must exist and must be in the sandbox
static char *ResolveInSandBox(const char *full_name, const char *sandboxed_path, int allow_new) {
    char *full_path = realpath(full_name, NULL);
    if (full_path) {
        if (InSandBox(full_path, sandboxed_path))
            return full_path;
        free(full_path);
        return NULL;
    }
    if (!allow_new)
        return NULL;

    int pos = -1;
    for (int i = 0; full_name[i]; i ++) {
#ifdef _WIN32
        if (full_name[i] == '\\')
            pos = i;
#endif
        if (full_name[i] == '/')
            pos = i;
    }
    if (pos < 0)
        return NULL;

    const char *name = full_name + pos + 1;
    if ((!name[0]) || (!strcmp(name, ".")) || (!strcmp(name, "..")))
        return NULL;
#ifdef _WIN32
    // drives and alternate data streams
    if (strchr(name, ':'))
        return NULL;
#else
    // the name exists, but it could not be resolved: a broken link, that may create a file outside of the sandbox
    struct stat buf;
    if (!lstat(full_name, &buf))
        return NULL;
#endif

    if (pos + 1 >= PATH_MAX)
        return NULL;
    char directory[PATH_MAX];
    memcpy(directory, full_name, pos + 1);
    directory[pos + 1] = 0;

    char *real_directory = realpath(directory, NULL);
    if (!real_directory)
        return NULL;

    int len = strlen(real_directory);
    char *res = (char *)malloc(len + strlen(name) + 2);
    if (res) {
        strcpy(res, real_directory);
        if ((len <= 0) || ((res[len - 1] != '/') && (res[len - 1] != '\\')))
            strcat(res, "/");
        if (InSandBox(res, sandboxed_path)) {
            strcat(res, name);
        } else {
            free(res);
            res = NULL;
        }
    }
    free(real_directory);
    return res;
}
//-----------------------------------------------------------------------------------
static char *SafePathEx(char *path, INVOKE_CALL Invoke, void *HANDLER, int allow_new) {
    if (!IsSandBoxed(Invoke, HANDLER))
        return strdup(path ? path : "");

    const char *file_path = NULL;
    static const char local_path[] = "./";

    if (!IS_OK(Invoke(INVOKE_FILENAME, HANDLER, &file_path)))
        file_path = NULL;

    if (!path)
        return strdup("");

    if ((!file_path) || (!file_path[0]))
        file_path = local_path;

    // realpath needs a buffer of at least PATH_MAX bytes (a smaller one aborts the process when built with _FORTIFY_SOURCE);
    // 1 more byte for the separator added at the end
    char sandboxed_path[PATH_MAX + 1];
    sandboxed_path[0] = 0;

    if ((file_path) && (file_path[0])) {
        for (int i = strlen(file_path) - 1; i >= 0; i --) {
            if ((file_path[i] == '/') || (file_path[i] == '\\')) {
                if (i < PATH_MAX - 1) {
                    char buffer[PATH_MAX];
                    buffer[0] = 0;
                    strncat(buffer, file_path, i);
                    if (realpath(buffer, sandboxed_path)) {
                        int len = strlen(sandboxed_path);
                        if ((len > 0) && (sandboxed_path[len - 1] != '/')) {
                            sandboxed_path[len] = '/';
                            sandboxed_path[len + 1] = 0;
                        }
                    } else  {
                        sandboxed_path[0] = 0;
                    }
                }
                break;
            } else
            if (!i) {
                if (getcwd(sandboxed_path, PATH_MAX) != NULL) {
                    int len = strlen(sandboxed_path);
                    if ((len > 0) && (sandboxed_path[len - 1] != '/')) {
                        sandboxed_path[len] = '/';
                        sandboxed_path[len + 1] = 0;
                    }
                }
            }
        }
    }

    if (!sandboxed_path[0])
        return strdup("");

    char *full_path;

    // a full path is accepted as it is when it leads inside the sandbox (links are followed before the check)
    if (IsAbsolutePath(path)) {
        full_path = ResolveInSandBox(path, sandboxed_path, allow_new);
        if (full_path)
            return full_path;
    }

    // anything else is relative to the directory of the application
    if ((!path[0]) || (strlen(sandboxed_path) + strlen(path) >= PATH_MAX))
        return strdup("");

    char path_temp[PATH_MAX];
    strcpy(path_temp, sandboxed_path);
    strcat(path_temp, path);

    full_path = ResolveInSandBox(path_temp, sandboxed_path, allow_new);
    if (full_path)
        return full_path;
    // always return non-null
    return strdup("");
}
//-----------------------------------------------------------------------------------
char *SafePath(char *path, INVOKE_CALL Invoke, void *HANDLER) {
    return SafePathEx(path, Invoke, HANDLER, 0);
}
//-----------------------------------------------------------------------------------
// for a file that may be created. Do not use it for commands (popen, exec): it accepts names that do not exist
char *SafePathNew(char *path, INVOKE_CALL Invoke, void *HANDLER) {
    return SafePathEx(path, Invoke, HANDLER, 1);
}
//-----------------------------------------------------------------------------------
