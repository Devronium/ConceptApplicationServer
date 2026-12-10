/* Generated from english.sbl by Snowball 3.2.1 - https://snowballstem.org/ */

#ifdef __cplusplus
extern "C" {
#endif

struct SN_env;

#define english_create_env SN_new_env_no_vars
#define english_close_env SN_delete_env

extern int english_stem(struct SN_env * z);

#ifdef __cplusplus
}
#endif
