#if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "os_filesystem.h"
#include "path_utils.h"
#include "utf8_utils.h"

#ifdef _WIN32
#include <direct.h>
#include <limits.h>
#else
#include <fcntl.h>
#include <linux/limits.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h> // malloc/free
#include <string.h> // strcmp/strlen/memcpy
#include <ctype.h>  // isdigit

/*
 * ==========================================================================
 * FILESYSTEM OPERATIONS MODULE - ARCHITECTURAL DISCLAIMER
 * ==========================================================================
 *
 * This module provides basic cross-platform functions for creating, copying,
 * moving, and renaming files and directories.
 *
 * IMPORTANT: These functions cover only the MINIMAL requirements. They do not
 * account for various edge cases, race conditions, or OS-specific architectural
 * nuances of complex file manipulations.
 *
 * For example:
 * - Metadata Preservation: File attributes, permissions, and timestamps are
 *   NOT preserved during copy/move operations.
 * - Links & Junctions: Symbolic links, junction points, and hardlinks are not
 *   properly handled. For instance, `fs_dir_copy` will explicitly abort and
 *   return an error if it encounters a symlink. Hardlinks are copied as
 *   independent files, breaking the link relationship.
 *
 * Additional limitations and unhandled edge cases include:
 * - Lack of Atomicity: Move operations (`fs_file_move`, `fs_dir_move`) are
 *   implemented as a "copy-then-delete" fallback. They are not atomic; a crash
 *   mid-operation can leave the filesystem in an inconsistent state (partial
 *   copies or duplicated data).
 * - Permissions & ACLs: POSIX directory creation uses hardcoded `0755`
 *   permissions. Extended attributes (xattrs) and Access Control Lists (ACLs)
 *   are completely ignored.
 * - Path Length Limits: The heavy reliance on fixed-size buffers (`PATH_MAX` /
 *   `MAX_PATH`) means the code will fail or truncate paths that exceed OS
 *   limits (e.g., Windows' 260-character limit without long-path prefixes, or
 *   deeply nested paths on Linux).
 * - TOCTOU Vulnerabilities: Patterns that check for existence before acting
 *   (e.g., `fs_path_exists` followed by creation) are susceptible to
 *   Time-of-Check to Time-of-Use race conditions.
 * - Sparse Files: Copying sparse files may fully allocate them on the
 *   destination, wasting disk space.
 * - File Locks: Operations do not gracefully handle sharing violations on
 *   Windows if files are locked by other processes.
 * - Rollback Failures: If `fs_dir_copy` fails midway, it attempts to rollback
 *   by deleting the destination. If this rollback fails, the user is left with
 *   a partially copied directory and no clear error state.
 *
 * CONCLUSION:
 * If your project requires a robust, "smart" filesystem implementation that
 * correctly handles these edge cases, you have two paths forward:
 * 1. Refactor and heavily extend this current codebase to support atomic
 *    operations, metadata preservation, and advanced OS-specific features.
 * 2. Replace this minimal wrapper with a mature, production-grade library
 *    designed for complex filesystem and I/O operations, such as `libuv`,
 *    `Boost.Filesystem`, or C++17 `std::filesystem`.
 * ==========================================================================
 */

typedef void (*fs_error_function)(int error_code, const char* description);
void fs_set_error_callback(fs_error_function callback_function);

static fs_error_function g_fs_error_callback = NULL;

void fs_set_error_callback(fs_error_function callback_function)
{
    g_fs_error_callback = callback_function;
}

static void fs_printf_error(int error_code, const char* format, ...)
{
    char description_buf[1024];

    if(g_fs_error_callback != NULL)
    {
        va_list args;
        va_start(args, format);
        vsnprintf(description_buf, sizeof(description_buf), format, args);
        va_end(args);

        description_buf[sizeof(description_buf) - 1] = '\0';

        g_fs_error_callback(error_code, description_buf);
    }
}

DIR* fs_opendir(const char* path_name)
{
    if(path_name == NULL || path_name[0] == '\0')
        return NULL;
#ifdef _WIN32
    // Get the absolute or full path name
    char full_path_name[MAX_PATH];
    if(_fullpath(full_path_name, path_name, MAX_PATH) == NULL)
        return NULL;

    // Remove trailing slashes
    char* full_path_name_end = full_path_name + strlen(full_path_name);
    while(full_path_name_end > full_path_name && (full_path_name_end[-1] == '\\' || full_path_name_end[-1] == '/'))
    {
        --full_path_name_end;
        *full_path_name_end = '\0';
    }

    DIR* dir = (DIR*)malloc(sizeof(DIR));
    if(dir == NULL)
        return NULL;

    dir->find_handle = INVALID_HANDLE_VALUE;
    dir->current_entry.d_name[0] = '\0';
    dir->is_invalid = 0;

    int initial_path_len = str_utf8_to_utf16(full_path_name, dir->initial_path, (int)_countof(dir->initial_path));
    if(initial_path_len == 0 || initial_path_len + 3 > (int)_countof(dir->initial_path)) // '3' is the length of the null-terminated wildcard ("\\*" + '\0')
        goto on_error;

    DWORD attrs = GetFileAttributesW(dir->initial_path);
    if(attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY))
        goto on_error;

    // Append wildcard (asterisk) to search for all files and directories in the specified path
    dir->initial_path[initial_path_len + 0] = '\\';
    dir->initial_path[initial_path_len + 1] = '*';
    dir->initial_path[initial_path_len + 2] = '\0';

    dir->find_handle = FindFirstFileW(dir->initial_path, &dir->find_data);
    if(dir->find_handle == INVALID_HANDLE_VALUE)
        goto on_error;

    return dir;

on_error:
    free(dir);
    return NULL;
#else
    return opendir(path_name);
#endif
}

struct dirent* fs_readdir(DIR* dir)
{
    if(dir == NULL)
        return NULL;
#ifdef _WIN32
    if(dir->find_handle == INVALID_HANDLE_VALUE)
        return NULL;

    dirent* entry = &dir->current_entry;

    // Determine the file type based on Windows file attributes.
    // Note: Explicit classification is only performed for directories (DT_DIR), regular files (DT_REG) and symlinks (DT_LNK). All other types (e.g., devices or pipes) fall back to DT_UNKNOWN.
    DWORD attrs = dir->find_data.dwFileAttributes;
    if(attrs & FILE_ATTRIBUTE_REPARSE_POINT)
        entry->d_type = DT_LNK;
    else if(attrs & FILE_ATTRIBUTE_DIRECTORY)
        entry->d_type = DT_DIR;
    else
    {
        DWORD non_reg_mask = FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_ENCRYPTED | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_TEMPORARY;
#ifdef FILE_ATTRIBUTE_INTEGRITY_STREAM
        non_reg_mask |= FILE_ATTRIBUTE_INTEGRITY_STREAM;
#endif
#ifdef FILE_ATTRIBUTE_NO_SCRUB_DATA
        non_reg_mask |= FILE_ATTRIBUTE_NO_SCRUB_DATA;
#endif
        entry->d_type = (attrs & non_reg_mask) ? DT_UNKNOWN : DT_REG;
    }

    int d_name_len = str_utf16_to_utf8(dir->find_data.cFileName, entry->d_name, (int)_countof(entry->d_name));
    if(d_name_len <= 0 || d_name_len + 1 >= (int)_countof(entry->d_name)) // Cannot convert file name to multi-byte string
    {
        dir->is_invalid = 1;
        FindClose(dir->find_handle);
        dir->find_handle = INVALID_HANDLE_VALUE;
        return NULL;
    }

    // Advance to the next file in the directory stream.
    // Note: If there are no more files, close the find handle and mark it as invalid.
    if(!FindNextFileW(dir->find_handle, &dir->find_data))
    {
        FindClose(dir->find_handle);
        dir->find_handle = INVALID_HANDLE_VALUE;

        if(GetLastError() != ERROR_NO_MORE_FILES)
            dir->is_invalid = 1;
    }

    return entry;
#else
    return readdir(dir);
#endif
}

int fs_closedir(DIR* dir)
{
    if(dir == NULL)
        return -1;
#ifdef _WIN32
    if(dir->find_handle != INVALID_HANDLE_VALUE)
    {
        FindClose(dir->find_handle);
        dir->find_handle = INVALID_HANDLE_VALUE;
    }

    free(dir);
    return 0;
#else
    return closedir(dir);
#endif
}

bool fs_path_exists(const char* path_name)
{
    if(path_name == NULL || path_name[0] == '\0')
        return false;
#ifdef _WIN32
    wchar_t path_name_w[PATH_MAX];
    int path_name_w_len = str_utf8_to_utf16(path_name, path_name_w, (int)_countof(path_name_w));
    if(path_name_w_len <= 0 || path_name_w_len + 1 >= (int)_countof(path_name_w)) // Cannot convert path name to multi-byte string
        return false;

    return GetFileAttributesW(path_name_w) != INVALID_FILE_ATTRIBUTES;
#else
    return access(path_name, F_OK) == 0;
#endif
}

bool fs_file_exists(const char* file_name)
{
    if(file_name == NULL || file_name[0] == '\0')
        return false;
#ifdef _WIN32
    wchar_t file_name_w[PATH_MAX];
    int file_name_w_len = str_utf8_to_utf16(file_name, file_name_w, (int)_countof(file_name_w));
    if(file_name_w_len <= 0 || file_name_w_len + 1 >= (int)_countof(file_name_w)) // Cannot convert file name to multi-byte string
        return false;

    DWORD attrs = GetFileAttributesW(file_name_w);
    if(attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY))
        return false;
#else
    struct stat st;
    if(stat(file_name, &st) != 0 || !S_ISREG(st.st_mode))
        return false;
#endif
    return true;
}

int fs_file_create(const char* file_name)
{
    if(file_name == NULL || file_name[0] == '\0')
        return -1;
#ifdef _WIN32
    wchar_t file_name_w[PATH_MAX];
    int file_name_w_len = str_utf8_to_utf16(file_name, file_name_w, (int)_countof(file_name_w));
    if(file_name_w_len <= 0 || file_name_w_len + 1 >= (int)_countof(file_name_w))
        return -1;

    FILE* file = _wfopen(file_name_w, L"ab");
#else
    FILE* file = fopen(file_name, "ab");
#endif
    if(file == NULL)
        return -1;

    fclose(file);
    return 0;
}

int fs_file_remove(const char* file_name)
{
    if(file_name == NULL || file_name[0] == '\0')
        return -1;
#ifdef _WIN32
    wchar_t file_name_w[PATH_MAX];
    int file_name_w_len = str_utf8_to_utf16(file_name, file_name_w, _countof(file_name_w));
    if(file_name_w_len <= 0 || file_name_w_len + 1 >= (int)_countof(file_name_w))
        return -1;

    DWORD attrs = GetFileAttributesW(file_name_w);
    if(attrs == INVALID_FILE_ATTRIBUTES || attrs & FILE_ATTRIBUTE_DIRECTORY)
        return -1;

    bool attr_readonly_cleared = false;
    if(attrs & FILE_ATTRIBUTE_READONLY)
    {
        attrs &= ~FILE_ATTRIBUTE_READONLY;
        if(SetFileAttributesW(file_name_w, attrs) != TRUE)
            return -1;

        attr_readonly_cleared = true;
    }

    if(DeleteFileW(file_name_w) == TRUE)
        return 0;

    if(attr_readonly_cleared)
    {
        DWORD attrs_new = GetFileAttributesW(file_name_w);
        if(attrs_new != INVALID_FILE_ATTRIBUTES)
            SetFileAttributesW(file_name_w, attrs_new | FILE_ATTRIBUTE_READONLY);
    }

    return -1;
#else
    return remove(file_name);
#endif
}

int fs_file_rename(const char* old_file_name, const char* new_file_name)
{
    if(old_file_name == NULL || old_file_name[0] == '\0')
        return -1;
    if(new_file_name == NULL || new_file_name[0] == '\0')
        return -1;
#ifdef _WIN32
    wchar_t file_old_name_w[PATH_MAX];
    int file_old_name_w_len = str_utf8_to_utf16(old_file_name, file_old_name_w, (int)_countof(file_old_name_w));
    if(file_old_name_w_len <= 0 || file_old_name_w_len + 1 >= (int)_countof(file_old_name_w))
        return -1;

    wchar_t file_new_name_w[PATH_MAX];
    int file_new_name_w_len = str_utf8_to_utf16(new_file_name, file_new_name_w, (int)_countof(file_new_name_w));
    if(file_new_name_w_len <= 0 || file_new_name_w_len + 1 >= (int)_countof(file_new_name_w))
        return -1;

    return MoveFileExW(file_old_name_w, file_new_name_w, MOVEFILE_REPLACE_EXISTING) == TRUE ? 0 : -1;
#else
    return rename(old_file_name, new_file_name);
#endif
}

int fs_file_copy(const char* src_file_name, const char* dst_file_name)
{
    if(src_file_name == NULL || src_file_name[0] == '\0')
        return -1;
    if(dst_file_name == NULL || dst_file_name[0] == '\0')
        return -1;
#ifdef _WIN32
    wchar_t file_src_name_w[PATH_MAX];
    int file_src_name_wlen = str_utf8_to_utf16(src_file_name, file_src_name_w, (int)_countof(file_src_name_w));
    if(file_src_name_wlen <= 0 || file_src_name_wlen + 1 >= (int)_countof(file_src_name_w))
        return -1;

    wchar_t file_dst_name_w[PATH_MAX];
    int file_dst_name_wlen = str_utf8_to_utf16(dst_file_name, file_dst_name_w, (int)_countof(file_dst_name_w));
    if(file_dst_name_wlen <= 0 || file_dst_name_wlen + 1 >= (int)_countof(file_dst_name_w))
        return -1;

    return CopyFileW(file_src_name_w, file_dst_name_w, FALSE) == TRUE ? 0 : -1;
#else
#define READ_BUF_SIZE 8192

    FILE* file_src = fopen(src_file_name, "rb");
    if(file_src == NULL)
        return -1;

    FILE* file_dst = fopen(dst_file_name, "wb");
    if(file_dst == NULL)
    {
        fclose(file_src);
        return -1;
    }

    int result = 0;

    void* read_buf = malloc(READ_BUF_SIZE);
    if(read_buf == NULL)
        result = -1;
    else
    {
        size_t read_bytes;
        while((read_bytes = fread(read_buf, 1, READ_BUF_SIZE, file_src)) > 0)
        {
            if(fwrite(read_buf, 1, read_bytes, file_dst) != read_bytes)
            {
                result = -1;
                break;
            }
        }

        if(ferror(file_src) != 0)
            result = -1;
        free(read_buf);
    }

    if(fclose(file_dst) != 0) // Delayed write errors occurred
        result = -1;

    fclose(file_src);

    if(result != 0)
        remove(dst_file_name); // Delete the incomplete file copy

    return result;
#endif
}

int fs_file_move(const char* src_file_name, const char* dst_file_name)
{
    if(fs_file_copy(src_file_name, dst_file_name) != 0)
        return -1;

   return fs_file_remove(src_file_name);
}

bool fs_dir_exists(const char* path_name)
{
    if(path_name == NULL || path_name[0] == '\0')
        return false;
#ifdef _WIN32
    wchar_t path_name_w[PATH_MAX];
    int path_name_w_len = str_utf8_to_utf16(path_name, path_name_w, (int)_countof(path_name_w));
    if(path_name_w_len <= 0 || path_name_w_len + 1 >= (int)_countof(path_name_w))
        return false;

    DWORD attrs = GetFileAttributesW(path_name_w);
    if(attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY))
        return false;
#else
    struct stat st;
    if(stat(path_name, &st) != 0 || !S_ISDIR(st.st_mode))
        return false;
#endif
    return true;
}

int fs_dir_create(const char* path_name)
{
    if(path_name == NULL || path_name[0] == '\0')
        return -1;
#ifdef _WIN32
    wchar_t path_name_w[PATH_MAX];
    int path_name_w_len = str_utf8_to_utf16(path_name, path_name_w, (int)_countof(path_name_w));
    if(path_name_w_len <= 0 || path_name_w_len + 1 >= (int)_countof(path_name_w))
        return -1;

    if(CreateDirectoryW(path_name_w, NULL) == TRUE)
        return 0;
    else if(GetLastError() == ERROR_ALREADY_EXISTS)
        return 0;

    return -1;
#else
    return mkdir(path_name, 0755);
#endif
}

int fs_dir_remove(const char* path_name)
{
    if(path_name == NULL || path_name[0] == '\0')
        return -1;
#ifdef _WIN32
    wchar_t path_name_w[PATH_MAX];
    int path_name_w_len = str_utf8_to_utf16(path_name, path_name_w, (int)_countof(path_name_w));
    if(path_name_w_len <= 0 || path_name_w_len + 1 >= (int)_countof(path_name_w))
        return -1;

    return RemoveDirectoryW(path_name_w) == TRUE ? 0 : -1;
#else
    return rmdir(path_name);
#endif
}

int fs_dir_remove_recursive(const char* path_name)
{
    if(path_name == NULL || path_name[0] == '\0')
        return -1;
#ifdef _WIN32
    wchar_t path_name_w[PATH_MAX];
    int path_name_w_len = str_utf8_to_utf16(path_name, path_name_w, (int)_countof(path_name_w));
    if(path_name_w_len <= 0 || path_name_w_len + 1 >= (int)_countof(path_name_w))
        return -1;

    DWORD attrs = GetFileAttributesW(path_name_w);
    if(attrs == INVALID_FILE_ATTRIBUTES)
        return -1;
    if(attrs & FILE_ATTRIBUTE_REPARSE_POINT)
        return fs_link_remove(path_name);
    if(!(attrs & FILE_ATTRIBUTE_DIRECTORY))
        return -1;
#else
    struct stat st;
    if(lstat(path_name, &st) != 0)
        return -1;
    if(S_ISLNK(st.st_mode))
        return fs_link_remove(path_name);
    if(!S_ISDIR(st.st_mode))
        return -1;
#endif
    DIR* dir = fs_opendir(path_name);
    if(dir == NULL)
        return -1;

    errno = 0;
    int result = 0;
    struct dirent* ent = NULL;
    while((ent = fs_readdir(dir)) != NULL)
    {
        if(strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
        {
            errno = 0;
            continue;
        }

        char sub_path[PATH_MAX];
        int len = snprintf(sub_path, sizeof(sub_path), "%s" DIR_SEPARATOR "%s", path_name, ent->d_name);
        if(len < 0 || len >= (int)sizeof(sub_path))
        {
            result = -1;
            break;
        }

        int ent_type = ent->d_type;
        if(ent_type == DT_UNKNOWN)
        {
#ifdef _WIN32
            wchar_t sub_path_w[PATH_MAX];
            int sub_path_w_len = str_utf8_to_utf16(sub_path, sub_path_w, (int)_countof(sub_path_w));
            if(sub_path_w_len <= 0 || sub_path_w_len + 1 >= (int)_countof(sub_path_w))
            {
                result = -1;
                break;
            }

            DWORD ent_attrs = GetFileAttributesW(sub_path_w);
            if(ent_attrs == INVALID_FILE_ATTRIBUTES)
            {
                DWORD err = GetLastError();
                if(err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
                    continue;

                result = -1;
                break;
            }

            if(ent_attrs & FILE_ATTRIBUTE_REPARSE_POINT)
                ent_type = DT_LNK;
            else if(ent_attrs & FILE_ATTRIBUTE_DIRECTORY)
                ent_type = DT_DIR;
            else
                ent_type = DT_REG;
#else
            struct stat ent_st;
            if(lstat(sub_path, &ent_st) != 0)
            {
                if(errno == ENOENT)
                    continue;

                result = -1;
                break;
            }

            if(S_ISLNK(ent_st.st_mode))
                ent_type = DT_LNK;
            else if(S_ISDIR(ent_st.st_mode))
                ent_type = DT_DIR;
            else
                ent_type = DT_REG;
#endif
        }

        if(ent_type == DT_DIR)
        {
            if(fs_dir_remove_recursive(sub_path) != 0)
            {
                result = -1;
                break;
            }
        }
        else if(ent_type == DT_LNK)
        {
            if(fs_link_remove(sub_path) != 0)
            {
                result = -1;
                break;
            }
        }
        else
        {
            if(fs_file_remove(sub_path) != 0)
            {
                result = -1;
                break;
            }
        }

        errno = 0;
    }

    if(result == 0)
    {
#ifdef _WIN32
        if(dir->is_invalid)
            result = -1;
#else
        if(errno != 0)
            result = -1;
#endif
    }

    fs_closedir(dir);

    if(result == 0 && fs_dir_remove(path_name) != 0)
        result = -1;

    return result;
}

int fs_dir_rename(const char* old_path_name, const char* new_path_name)
{
    if(!fs_dir_exists(old_path_name))
        return -1;

    return fs_file_rename(old_path_name, new_path_name);
}

int fs_dir_copy(const char* src_path_name, const char* dst_path_name)
{
    if(src_path_name == NULL || src_path_name[0] == '\0')
        return -1;
    if(dst_path_name == NULL || dst_path_name[0] == '\0')
        return -1;
#ifdef _WIN32
    wchar_t src_path_name_w[PATH_MAX];
    int src_path_name_w_len = str_utf8_to_utf16(src_path_name, src_path_name_w, _countof(src_path_name_w));
    if(src_path_name_w_len <= 0 || src_path_name_w_len + 1 >= (int)_countof(src_path_name_w))
        return -1;

    DWORD attrs = GetFileAttributesW(src_path_name_w);
    if(attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY))
        return -1;
#else
    struct stat st;
    if(stat(src_path_name, &st) != 0 || !S_ISDIR(st.st_mode))
        return -1;
#endif

    bool dst_is_existed = fs_dir_exists(dst_path_name);

    if(fs_dir_create(dst_path_name) != 0)
        return -1;

    DIR* dir = fs_opendir(src_path_name);
    if(dir == NULL)
        return -1;

    errno = 0;
    int result = 0;
    struct dirent* ent = NULL;
    while((ent = fs_readdir(dir)) != NULL)
    {
        if(strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
        {
            errno = 0;
            continue;
        }

        char src_sub_path_name[PATH_MAX];
        char dst_sub_path_name[PATH_MAX];
        int src_len = snprintf(src_sub_path_name, sizeof(src_sub_path_name), "%s" DIR_SEPARATOR "%s", src_path_name, ent->d_name);
        int dst_len = snprintf(dst_sub_path_name, sizeof(dst_sub_path_name), "%s" DIR_SEPARATOR "%s", dst_path_name, ent->d_name);

        if(src_len < 0 || src_len >= (int)sizeof(src_sub_path_name) || dst_len < 0 || dst_len >= (int)sizeof(dst_sub_path_name))
        {
            result = -1;
            break;
        }

        int ent_type = ent->d_type;
        if(ent_type == DT_UNKNOWN)
        {
#ifdef _WIN32
            wchar_t src_sub_path_name_w[PATH_MAX];
            int src_sub_path_name_w_len = str_utf8_to_utf16(src_sub_path_name, src_sub_path_name_w, (int)_countof(src_sub_path_name_w));
            if(src_sub_path_name_w_len <= 0 || src_sub_path_name_w_len + 1 >= (int)_countof(src_sub_path_name_w))
            {
                result = -1;
                break;
            }

            DWORD ent_attrs = GetFileAttributesW(src_sub_path_name_w);
            if(ent_attrs == INVALID_FILE_ATTRIBUTES)
            {
                DWORD err = GetLastError();
                if(err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
                    continue;

                result = -1;
                break;
            }

            if(ent_attrs & FILE_ATTRIBUTE_REPARSE_POINT)
                ent_type = DT_LNK;
            else if(ent_attrs & FILE_ATTRIBUTE_DIRECTORY)
                ent_type = DT_DIR;
            else
                ent_type = DT_REG;
#else
            struct stat ent_st;
            if(lstat(src_sub_path_name, &ent_st) != 0)
            {
                if(errno == ENOENT)
                    continue;

                result = -1;
                break;
            }

            if(S_ISLNK(ent_st.st_mode))
                ent_type = DT_LNK;
            else if(S_ISDIR(ent_st.st_mode))
                ent_type = DT_DIR;
            else
                ent_type = DT_REG;
#endif
        }

        if(ent_type == DT_DIR)
        {
            if(fs_dir_copy(src_sub_path_name, dst_sub_path_name) != 0)
            {
                result = -1;
                break;
            }
        }
        else if(ent_type == DT_REG)
        {
            if(fs_file_copy(src_sub_path_name, dst_sub_path_name) != 0)
            {
                result = -1;
                break;
            }
        }
        // TODO: decide how to handle symbolic link or junction point
        else
        {
            result = -1;
            break;
        }

        errno = 0;
    }

    if(result == 0)
    {
#ifdef _WIN32
        if(dir->is_invalid)
            result = -1;
#else
        if(errno != 0)
            result = -1;
#endif
    }

    fs_closedir(dir);

    if(result != 0 && !dst_is_existed)
        fs_dir_remove_recursive(dst_path_name); // Rollback of a partial copy

    return result;
}

int fs_dir_move(const char* src_path_name, const char* dst_path_name)
{
    if(fs_dir_copy(src_path_name, dst_path_name) != 0)
        return -1;

    return fs_dir_remove_recursive(src_path_name);
}

int fs_link_remove(const char* path_name)
{
    if(path_name == NULL || path_name[0] == '\0')
        return -1;
#ifdef _WIN32
    wchar_t path_name_w[PATH_MAX];
    int path_name_w_len = str_utf8_to_utf16(path_name, path_name_w, (int)_countof(path_name_w));
    if(path_name_w_len <= 0 || path_name_w_len + 1 >= (int)_countof(path_name_w))
        return -1;

    DWORD attrs = GetFileAttributesW(path_name_w);
    if(attrs == INVALID_FILE_ATTRIBUTES)
        return -1;

    // A junction/directory symlink can only be removed using RemoveDirectoryW.
    // However, for broken links, the 'FILE_ATTRIBUTE_DIRECTORY' bit might be absent—therefore, we try both options.
    bool is_dir_link = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    bool result = is_dir_link ? RemoveDirectoryW(path_name_w) : DeleteFileW(path_name_w);
    if(!result)
        result = is_dir_link ? DeleteFileW(path_name_w) : RemoveDirectoryW(path_name_w);

    return result == true ? 0 : -1;
#else
    return unlink(path_name);
#endif
}

int64_t fs_get_file_mod_time_ns(const char* path_name)
{
    if(path_name == NULL || path_name[0] == '\0')
        return -1;
#ifdef _WIN32
    wchar_t path_name_w[PATH_MAX];
    int path_name_w_len = str_utf8_to_utf16(path_name, path_name_w, _countof(path_name_w));
    if(path_name_w_len <= 0 || path_name_w_len + 1 >= (int)_countof(path_name_w))
        return -1;

    WIN32_FILE_ATTRIBUTE_DATA attr;
    if(!GetFileAttributesExW(path_name_w, GetFileExInfoStandard, &attr))
        return -1;

    ULARGE_INTEGER mod_time;
    mod_time.LowPart = attr.ftLastWriteTime.dwLowDateTime;
    mod_time.HighPart = attr.ftLastWriteTime.dwHighDateTime;

    if(mod_time.QuadPart == 0ULL || mod_time.QuadPart < 116444736000000000ULL)
        return -1;

    // Re-bias 1/1/1601 to 1/1/1970
    mod_time.QuadPart -= 116444736000000000ULL;

    if(mod_time.QuadPart > (ULLONG_MAX / 100ULL))
        return -1;

    // Converting to Unix nanoseconds
    uint64_t ns_since_epoch = mod_time.QuadPart * 100ULL;
    return (int64_t)ns_since_epoch;
#else
#if defined(__linux__) && defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 28))
    struct statx stx;
    if(statx(AT_FDCWD, path_name, AT_STATX_SYNC_AS_STAT, STATX_MTIME, &stx) != 0)
        return -1;

    // Converting timespec to nanoseconds
    return (int64_t)(stx.stx_mtime.tv_sec) * 1000000000LL + (int64_t)(stx.stx_mtime.tv_nsec);
#else
    struct stat st;
    if(stat(path_name, &st) != 0)
        return -1;
#if defined(__APPLE__) || defined(__FreeBSD__)
    return (int64_t)(st.st_mtimespec.tv_sec) * 1000000000LL + (int64_t)(st.st_mtimespec.tv_nsec);
#else
    return (int64_t)(st.st_mtim.tv_sec) * 1000000000LL + (int64_t)(st.st_mtim.tv_nsec);
#endif
#endif
#endif
}

int fs_get_unique_name_for_existing_path(const char* src_path, const char* dst_dir, char* out_path, size_t out_size, bool is_dir)
{
    if(out_path == NULL || out_size == 0)
        return -1;

    out_path[0] = '\0';

    const char* src_name = path_get_base_name_no_alloc(src_path);
    if(src_name == NULL || dst_dir == NULL)
        return -1;

    char src_name_base[PATH_MAX]; // Base filename (no extension)
    char src_name_ext[PATH_MAX];  // Filename extension

    src_name_base[0] = '\0';
    src_name_ext[0] = '\0';

    const char* dot = is_dir ? NULL : strrchr(src_name, '.');
    if(dot != NULL && dot != src_name)
    {
        size_t name_len = (size_t)(dot - src_name);
        size_t ext_len = strlen(dot);
        if(name_len >= sizeof(src_name_base) || ext_len >= sizeof(src_name_ext))
            return -1;

        memcpy(src_name_base, src_name, name_len);
        src_name_base[name_len] = '\0';
        memcpy(src_name_ext, dot, ext_len + 1);
    }
    else
    {
        size_t name_len = strlen(src_name);
        if(name_len >= sizeof(src_name_base))
            return -1;
        memcpy(src_name_base, src_name, name_len + 1);
    }

    // Try "<name>"
    int len = snprintf(out_path, out_size, "%s" DIR_SEPARATOR "%s%s", dst_dir, src_name_base, src_name_ext);
    if(len < 0 || len >= (int)out_size)
        return -1;
    if(!fs_path_exists(out_path))
    {
        out_path[0] = '\0';
        return -1;
    }

    // Try "<name> copy"
    len = snprintf(out_path, out_size, "%s" DIR_SEPARATOR "%s copy%s", dst_dir, src_name_base, src_name_ext);
    if(len < 0 || len >= (int)out_size)
        return -1;
    if(!fs_path_exists(out_path))
        return -1;

    int next_copy_num = 0;
    bool has_base_copy = false;

    DIR* dir = fs_opendir(dst_dir);
    if(dir != NULL)
    {
        size_t src_name_base_len = strlen(src_name_base);
        size_t src_name_ext_len = strlen(src_name_ext);

        struct dirent* entry = NULL;
        while((entry = fs_readdir(dir)) != NULL)
        {
            const char* entry_name = entry->d_name;
            size_t entry_name_len = strlen(entry_name);

            // Search for a file name by pattern: "<name> copy.<extension>"
            if(entry_name_len == src_name_base_len + 5 + src_name_ext_len)
            {
                if(strncmp(entry_name, src_name_base, src_name_base_len) == 0 && strncmp(entry_name + src_name_base_len, " copy", 5) == 0)
                {
                    if(strcmp(entry_name + entry_name_len - src_name_ext_len, src_name_ext) == 0)
                        has_base_copy = true;
                }
            }

            // Search for a file name by pattern: "<name> copy <N>.<extension>"
            if(entry_name_len > src_name_base_len + 6 + src_name_ext_len)
            {
                if(strncmp(entry_name, src_name_base, src_name_base_len) == 0 && strncmp(entry_name + src_name_base_len, " copy ", 6) == 0)
                {
                    if(strcmp(entry_name + entry_name_len - src_name_ext_len, src_name_ext) == 0)
                    {
                        size_t num_len = entry_name_len - src_name_base_len - 6 - src_name_ext_len;
                        if(num_len < 16)
                        {
                            char num_str[16];
                            memcpy(num_str, entry_name + src_name_base_len + 6, num_len);
                            num_str[num_len] = '\0';

                            bool is_num = true;
                            for(size_t i = 0; i < num_len; ++i)
                            {
                                if(!isdigit((unsigned char)num_str[i]))
                                {
                                    is_num = false;
                                    break;
                                }
                            }

                            if(is_num)
                            {
                                int n = atoi(num_str);
                                if(n > next_copy_num)
                                    next_copy_num = n;
                            }
                        }
                    }
                }
            }
        }

        fs_closedir(dir);
    }

    if(!has_base_copy)
        len = snprintf(out_path, out_size, "%s" DIR_SEPARATOR "%s copy%s", dst_dir, src_name_base, src_name_ext);
    else
        len = snprintf(out_path, out_size, "%s" DIR_SEPARATOR "%s copy %d%s", dst_dir, src_name_base, next_copy_num + 1, src_name_ext);

    if(len < 0 || len >= (int)out_size)
        return -1;

    return 0;
}
