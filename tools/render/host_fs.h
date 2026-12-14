// SPDX-License-Identifier: Apache-2.0
// Host-only forced include: keep device paths in the code, route SD I/O inside build/.
#pragma once
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(_WIN32)
#include <direct.h>
#endif
static inline const char* tos_host_path(const char* path, char out[4096]) {
    if (!path || strncmp(path,"/sdcard",7) || (path[7] && path[7]!='/')) return path;
    if (snprintf(out,4096,"build/sdcard%s",path+7)>=4096) { errno=ENAMETOOLONG; return NULL; }
    return out;
}
static inline FILE* tos_host_fopen(const char* path,const char* mode) {
    char b[4096]; const char* p=tos_host_path(path,b); return p ? fopen(p,mode) : NULL;
}
static inline DIR* tos_host_opendir(const char* path) {
    char b[4096]; const char* p=tos_host_path(path,b); return p ? opendir(p) : NULL;
}
static inline int tos_host_stat(const char* path,struct stat* st) {
    char b[4096]; const char* p=tos_host_path(path,b); return p ? stat(p,st) : -1;
}
#if defined(_WIN32)
static inline int tos_host_mkdir(const char* path,mode_t mode) {
    char b[4096]; const char* p=tos_host_path(path,b);
    (void)mode;
    return p ? _mkdir(p) : -1;
}
#else
static inline int tos_host_mkdir(const char* path,mode_t mode) {
    char b[4096]; const char* p=tos_host_path(path,b); return p ? mkdir(p,mode) : -1;
}
#endif
static inline int tos_host_access(const char* path,int mode) {
    char b[4096]; const char* p=tos_host_path(path,b); return p ? access(p,mode) : -1;
}
static inline int tos_host_remove(const char* path) {
    char b[4096]; const char* p=tos_host_path(path,b); return p ? remove(p) : -1;
}
static inline int tos_host_rmdir(const char* path) {
    char b[4096]; const char* p=tos_host_path(path,b); return p ? rmdir(p) : -1;
}
static inline int tos_host_rename(const char* from,const char* to) {
    char a[4096],b[4096]; const char* p=tos_host_path(from,a); const char* q=tos_host_path(to,b);
    return p && q ? rename(p,q) : -1;
}
#if defined(_WIN32)
static inline int tos_host_symlink(const char* target,const char* path) {
    (void)target; (void)path; errno = ENOSYS; return -1;
}
#else
static inline int tos_host_symlink(const char* target,const char* path) {
    char b[4096]; const char* p=tos_host_path(path,b); return p ? symlink(target,p) : -1;
}
#endif
#define fopen(...) tos_host_fopen(__VA_ARGS__)
#define opendir(...) tos_host_opendir(__VA_ARGS__)
#define stat(...) tos_host_stat(__VA_ARGS__)
#define mkdir(...) tos_host_mkdir(__VA_ARGS__)
#define access(...) tos_host_access(__VA_ARGS__)
#define remove(...) tos_host_remove(__VA_ARGS__)
#define rmdir(...) tos_host_rmdir(__VA_ARGS__)
#define rename(...) tos_host_rename(__VA_ARGS__)
#define symlink(...) tos_host_symlink(__VA_ARGS__)
