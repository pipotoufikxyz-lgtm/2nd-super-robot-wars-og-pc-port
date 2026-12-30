/*
 * ps3recomp - deleting host files for the guest
 *
 * A guest path becomes a host path through several layers (mount table,
 * PS3_GAME fallback, environment roots), so the text of the path says little
 * about what a delete would hit. Every guest delete therefore ends here, and
 * the object itself is checked, not its name:
 *
 *  - the guest path may not hold "..", ":" or "\" (ps3_delete_guest_path_ok);
 *  - the object must lie strictly inside one of the port's own folders:
 *    PS3_HDD0_ROOT, PS3_HDD1_ROOT, PS3_GAMEDATA_ROOT or ./gamedata, or a root
 *    the caller names. A path that falls back to the game tree is refused;
 *  - nothing with PS3_DISC.SFB in a folder above it is ever deleted: that is a
 *    game disc;
 *  - a link (symbolic link, junction) is never deleted and never followed out
 *    of the root.
 *
 * On Windows the object is opened first, without following a link, its real
 * path is asked from the handle, and the delete goes through that same handle:
 * nothing can be swapped between the check and the delete.
 */
#ifndef PS3RECOMP_SAFE_DELETE_H
#define PS3RECOMP_SAFE_DELETE_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifdef __GNUC__
#define PS3_SD_UNUSED __attribute__((unused))
#else
#define PS3_SD_UNUSED
#endif

typedef enum {
    PS3_DELETE_OK = 0,
    PS3_DELETE_NOENT,
    PS3_DELETE_REFUSED,    /* outside the port's folders, a disc, or a link */
    PS3_DELETE_NOTDIR,
    PS3_DELETE_ISDIR,
    PS3_DELETE_NOTEMPTY,
    PS3_DELETE_FAILED      /* the host said no: in use, read-only, ... */
} ps3_delete_result;

enum { PS3_SD_PATH = 2048, PS3_SD_DEPTH = 32 };

/* The text rules for a guest path. */
static PS3_SD_UNUSED int ps3_delete_guest_path_ok(const char* p)
{
    if (!p || !*p) return 0;
    for (const char* c = p; *c; ) {
        const char* e = c;
        while (*e && *e != '/') { if (*e == '\\' || *e == ':') return 0; e++; }
        if (e - c == 2 && c[0] == '.' && c[1] == '.') return 0;
        c = *e ? e + 1 : e;
    }
    return 1;
}

/* A folder name used as one component below a root: PS3 directory names. */
static PS3_SD_UNUSED int ps3_delete_dir_name_ok(const char* p, size_t max_len)
{
    if (!p) return 0;
    size_t n = 0;
    for (; p[n]; n++) {
        const char c = p[n];
        if (n >= max_len) return 0;
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
            return 0;
    }
    return n > 0;
}

/* ---- host layer ---- */
#ifdef _WIN32
#define PS3_SD_SEP '\\'
static ps3_delete_result ps3_sd_error(DWORD e)
{
    switch (e) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_NAME: return PS3_DELETE_NOENT;
    case ERROR_DIR_NOT_EMPTY: return PS3_DELETE_NOTEMPTY;
    default: return PS3_DELETE_FAILED;
    }
}
/* The real path of what `path` names; with follow == 0 a link stays a link. */
static ps3_delete_result ps3_sd_open(const char* path, DWORD access, int follow, HANDLE* h, char* real, DWORD* attr)
{
    *h = CreateFileA(path, access | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                     OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | (follow ? 0 : FILE_FLAG_OPEN_REPARSE_POINT), NULL);
    if (*h == INVALID_HANDLE_VALUE) return ps3_sd_error(GetLastError());
    BY_HANDLE_FILE_INFORMATION bi;
    const DWORD n = GetFinalPathNameByHandleA(*h, real, PS3_SD_PATH, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!n || n >= PS3_SD_PATH || !GetFileInformationByHandle(*h, &bi)) {
        CloseHandle(*h); *h = INVALID_HANDLE_VALUE;
        return PS3_DELETE_REFUSED;
    }
    *attr = bi.dwFileAttributes;
    return PS3_DELETE_OK;
}
static int ps3_sd_real_root(const char* root, char* real)
{
    HANDLE h; DWORD attr;
    if (ps3_sd_open(root, 0, 1, &h, real, &attr) != PS3_DELETE_OK) return 0;
    CloseHandle(h);
    return (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}
static int ps3_sd_same(const char* a, const char* b, size_t n)
{
    /* the file system's own rule, not the C locale's */
    return CompareStringA(LOCALE_INVARIANT, NORM_IGNORECASE, a, (int)n, b, (int)n) == CSTR_EQUAL;
}
static int ps3_sd_exists(const char* p) { return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES; }
#else
#define PS3_SD_SEP '/'
static int ps3_sd_real_root(const char* root, char* real)
{
    char tmp[PATH_MAX]; struct stat st;
    if (!realpath(root, tmp) || strlen(tmp) >= PS3_SD_PATH || stat(tmp, &st) || !S_ISDIR(st.st_mode)) return 0;
    strcpy(real, tmp);
    return 1;
}
static int ps3_sd_same(const char* a, const char* b, size_t n) { return !strncmp(a, b, n); }
static int ps3_sd_exists(const char* p) { return access(p, F_OK) == 0; }
#endif

static int ps3_sd_inside(const char* real, const char* root)
{
    char r[PS3_SD_PATH];
    if (!root || !*root || !ps3_sd_real_root(root, r)) return 0;
    size_t n = strlen(r);
    while (n && r[n - 1] == PS3_SD_SEP) n--;
    return strlen(real) > n + 1 && real[n] == PS3_SD_SEP && ps3_sd_same(real, r, n);
}

static int ps3_sd_is(const char* real, const char* root)
{
    char r[PS3_SD_PATH];
    if (!root || !*root || !ps3_sd_real_root(root, r)) return 0;
    size_t n = strlen(r);
    while (n && r[n - 1] == PS3_SD_SEP) n--;
    return strlen(real) == n && ps3_sd_same(real, r, n);
}

/* 1 when the object at the real path may be deleted. `root` (may be NULL)
 * replaces the configured roots. */
static int ps3_sd_allowed(const char* real, const char* root)
{
    char p[PS3_SD_PATH + 16];
    snprintf(p, PS3_SD_PATH, "%s", real);
    for (char* c; (c = strrchr(p, PS3_SD_SEP)) != NULL; *c = 0) {
        strcpy(c + 1, "PS3_DISC.SFB");
        if (ps3_sd_exists(p)) return 0;
    }
    const char* hdd0 = getenv("PS3_HDD0_ROOT");
    const char* hdd1 = getenv("PS3_HDD1_ROOT");
    const char* data = getenv("PS3_GAMEDATA_ROOT");
    /* the roots may lie in each other; none of them is ever deleted */
    if (ps3_sd_is(real, hdd0) || ps3_sd_is(real, hdd1) || ps3_sd_is(real, data)) return 0;
    if (root) return ps3_sd_inside(real, root);
    return ps3_sd_inside(real, hdd0) || ps3_sd_inside(real, hdd1) || ps3_sd_inside(real, data) ||
           ps3_sd_inside(real, "./gamedata");
}

/* Delete one file (want_dir 0) or one empty folder (want_dir 1). */
static ps3_delete_result ps3_sd_one(const char* path, int want_dir, const char* root)
{
    char real[PS3_SD_PATH];
    ps3_delete_result r;
#ifdef _WIN32
    HANDLE h; DWORD attr;
    r = ps3_sd_open(path, DELETE, 0, &h, real, &attr);
    if (r == PS3_DELETE_FAILED) {   /* no right to delete it: say so only for something of ours */
        HANDLE q;
        if (ps3_sd_open(path, 0, 0, &q, real, &attr) == PS3_DELETE_OK) {
            CloseHandle(q);
            if (!ps3_sd_allowed(real, root)) r = PS3_DELETE_REFUSED;
        }
    }
    if (r == PS3_DELETE_OK) {
        FILE_DISPOSITION_INFO di = { TRUE };
        const int is_dir = (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if ((attr & FILE_ATTRIBUTE_REPARSE_POINT) || !ps3_sd_allowed(real, root)) r = PS3_DELETE_REFUSED;
        else if (is_dir != want_dir) r = is_dir ? PS3_DELETE_ISDIR : PS3_DELETE_NOTDIR;
        else if (!SetFileInformationByHandle(h, FileDispositionInfo, &di, sizeof di)) r = ps3_sd_error(GetLastError());
        CloseHandle(h);
    }
#else
    char parent[PATH_MAX], rp[PATH_MAX]; struct stat st;
    size_t n = strlen(path);
    while (n > 1 && path[n - 1] == '/') n--;
    if (n >= sizeof parent) return PS3_DELETE_REFUSED;
    memcpy(parent, path, n); parent[n] = 0;
    char clean[PATH_MAX]; strcpy(clean, parent);
    char* s = strrchr(parent, '/');
    const char* leaf = s ? clean + (s - parent) + 1 : clean;
    if (!s) strcpy(parent, "."); else if (s == parent) s[1] = 0; else *s = 0;
    if (lstat(clean, &st)) return errno == ENOENT || errno == ENOTDIR ? PS3_DELETE_NOENT : PS3_DELETE_FAILED;
    if (!*leaf || !strcmp(leaf, ".") || !strcmp(leaf, "..") || !realpath(parent, rp) ||
        (size_t)snprintf(real, sizeof real, "%s/%s", strcmp(rp, "/") ? rp : "", leaf) >= sizeof real)
        r = PS3_DELETE_REFUSED;
    else if (S_ISLNK(st.st_mode) || !ps3_sd_allowed(real, root)) r = PS3_DELETE_REFUSED;
    else if (!!S_ISDIR(st.st_mode) != want_dir) r = want_dir ? PS3_DELETE_NOTDIR : PS3_DELETE_ISDIR;
    else if ((want_dir ? rmdir(real) : unlink(real)) == 0) r = PS3_DELETE_OK;
    else r = errno == ENOTEMPTY || errno == EEXIST ? PS3_DELETE_NOTEMPTY : PS3_DELETE_FAILED;
#endif
    if (r == PS3_DELETE_REFUSED)
        fprintf(stderr, "[delete] REFUSED: '%s' is a link, on a disc or outside the port's folders\n", path);
    return r;
}

static PS3_SD_UNUSED ps3_delete_result ps3_delete_file(const char* host_path) { return ps3_sd_one(host_path, 0, NULL); }
static PS3_SD_UNUSED ps3_delete_result ps3_delete_empty_dir(const char* host_path) { return ps3_sd_one(host_path, 1, NULL); }

/* Walk a folder: remove == 0 only looks for something that forbids the delete. */
static ps3_delete_result ps3_sd_walk(const char* dir, const char* root, int remove, int depth)
{
    char sub[PS3_SD_PATH];
    ps3_delete_result r = PS3_DELETE_OK;
    if (depth > PS3_SD_DEPTH) return PS3_DELETE_REFUSED;
#ifdef _WIN32
    WIN32_FIND_DATAA fd;
    if ((size_t)snprintf(sub, sizeof sub, "%s\\*", dir) >= sizeof sub) return PS3_DELETE_REFUSED;
    HANDLE f = FindFirstFileA(sub, &fd);
    if (f == INVALID_HANDLE_VALUE) return ps3_sd_error(GetLastError());
    do {
        const char* name = fd.cFileName;
        const int link = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        const int is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    DIR* d = opendir(dir);
    if (!d) return errno == ENOENT ? PS3_DELETE_NOENT : PS3_DELETE_FAILED;
    for (struct dirent* e; r == PS3_DELETE_OK && (e = readdir(d)) != NULL; ) {
        const char* name = e->d_name;
        struct stat st;
        if ((size_t)snprintf(sub, sizeof sub, "%s/%s", dir, name) >= sizeof sub || lstat(sub, &st)) { r = PS3_DELETE_FAILED; break; }
        const int link = S_ISLNK(st.st_mode) != 0;
        const int is_dir = S_ISDIR(st.st_mode) != 0;
#endif
        if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
        if (link || !strcmp(name, "PS3_DISC.SFB")) r = PS3_DELETE_REFUSED;
        else if ((size_t)snprintf(sub, sizeof sub, "%s%c%s", dir, PS3_SD_SEP, name) >= sizeof sub) r = PS3_DELETE_REFUSED;
        else if (is_dir) r = ps3_sd_walk(sub, root, remove, depth + 1);
        else if (remove) r = ps3_sd_one(sub, 0, root);
#ifdef _WIN32
    } while (r == PS3_DELETE_OK && FindNextFileA(f, &fd));
    FindClose(f);
#else
    }
    closedir(d);
#endif
    if (r == PS3_DELETE_OK && remove) r = ps3_sd_one(dir, 1, root);
    return r;
}

/* Delete the folder `name` directly below `root` with everything in it. The
 * whole tree is looked at first: one link or disc marker anywhere in it, and
 * nothing is deleted at all. */
static PS3_SD_UNUSED ps3_delete_result ps3_delete_tree(const char* root, const char* name, size_t max_name)
{
    char path[PS3_SD_PATH], real[PS3_SD_PATH];
    if (!root || !*root || !ps3_delete_dir_name_ok(name, max_name)) return PS3_DELETE_REFUSED;
    if (!ps3_sd_real_root(root, real)) return PS3_DELETE_NOENT;
    if ((size_t)snprintf(path, sizeof path, "%s%c%s", root, PS3_SD_SEP, name) >= sizeof path) return PS3_DELETE_REFUSED;
#ifdef _WIN32
    const DWORD attr = GetFileAttributesA(path);
    if (attr == INVALID_FILE_ATTRIBUTES) return PS3_DELETE_NOENT;
    const int link = (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0, is_dir = (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat st;
    if (lstat(path, &st)) return PS3_DELETE_NOENT;
    const int link = S_ISLNK(st.st_mode) != 0, is_dir = S_ISDIR(st.st_mode) != 0;
#endif
    ps3_delete_result r = link ? PS3_DELETE_REFUSED : !is_dir ? PS3_DELETE_NOTDIR : PS3_DELETE_OK;
    if (r == PS3_DELETE_OK) {
        char full[PS3_SD_PATH];
        snprintf(full, sizeof full, "%s%c%s", real, PS3_SD_SEP, name);
        if (!ps3_sd_allowed(full, root)) r = PS3_DELETE_REFUSED;
    }
    if (r == PS3_DELETE_OK) r = ps3_sd_walk(path, root, 0, 0);
    if (r == PS3_DELETE_REFUSED) {
        fprintf(stderr, "[delete] REFUSED: folder '%s': a link or a disc is involved; nothing was deleted\n", path);
        return r;
    }
    return r == PS3_DELETE_OK ? ps3_sd_walk(path, root, 1, 0) : r;
}

#endif /* PS3RECOMP_SAFE_DELETE_H */
