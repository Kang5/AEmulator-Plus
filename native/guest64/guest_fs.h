#ifndef AEMU_GUEST_FS_H
#define AEMU_GUEST_FS_H

enum {
    GUESTFS_FCHDIR = 50,
    GUESTFS_O_PATH = 010000000,
    GUESTFS_O_CLOEXEC = 02000000,
    GUESTFS_O_NOFOLLOW = 0100000,
    GUESTFS_O_CREAT = 0100,
    GUESTFS_O_EXCL = 0200,
    GUESTFS_O_TRUNC = 01000,
    GUESTFS_O_TMPFILE_BIT = 020000000,
    GUESTFS_O_ACCMODE = 3,
    GUESTFS_EACCES = 13,
    GUESTFS_ENOENT = 2,
};

static int guestfs_inside(const char *path, const char *root, u64 len)
{
    return len && pre(path, root) && (!path[len] || path[len] == '/');
}

static int guestfs_visible(const char *path)
{
    return guestfs_inside(path, g_root, g_rootlen) ||
           guestfs_inside(path, g_sd, g_sdlen);
}

static long guestfs_descriptor_path(long fd, char *path)
{
    char link[40] = "/proc/self/fd/";
    char digits[24];
    const char *number;
    long count;

    if ((int)fd == AT_FDCWD) {
        return S2(NR_getcwd, path, PATH_MAX);
    }
    if ((int)fd < 0) return -9;
    number = utoa((u32)fd, digits + sizeof digits);
    memcpy(link + 14, number, slen(number) + 1);
    count = S4(NR_readlinkat, AT_FDCWD, link, path, PATH_MAX - 1);
    if (count < 0) return count;
    path[count] = 0;
    return count + 1;
}

static int guestfs_parent_component(const char *path)
{
    const char *p;

    if (!path || path[0] == '/') return 0;
    for (p = path; *p; p++) {
        if ((p == path || p[-1] == '/') && p[0] == '.' && p[1] == '.' &&
            (!p[2] || p[2] == '/')) return 1;
    }
    return 0;
}

static const char *guestfs_at(long dirfd, const char *path, char *out, char *scratch, int *err)
{
    const char *translated;
    long count;
    u64 len;
    u64 suffix;

    if (!guestfs_parent_component(path)) return xl(path, out, err);
    count = guestfs_descriptor_path(dirfd, scratch);
    if (count < 0) {
        *err = (int)count;
        return 0;
    }
    if (!guestfs_visible(scratch)) {
        *err = -GUESTFS_EACCES;
        return 0;
    }
    unxl(scratch);
    len = slen(scratch);
    suffix = slen(path);
    if (len + suffix + 2 > PATH_MAX) {
        *err = -ENAMETOOLONG;
        return 0;
    }
    scratch[len] = '/';
    memcpy(scratch + len + 1, path, suffix + 1);
    translated = xl(scratch, out, err);
    if (translated != scratch) return translated;
    memcpy(out, scratch, slen(scratch) + 1);
    return out;
}

static int guestfs_owned_fd(long fd, char *scratch)
{
    return guestfs_descriptor_path(fd, scratch) > 0 && guestfs_visible(scratch);
}

static int guestfs_target_owned(long dirfd, const char *path, int follow, char *scratch)
{
    long fd;
    int owned;

    fd = S4(NR_openat, dirfd, path,
            GUESTFS_O_PATH | GUESTFS_O_CLOEXEC | (follow ? 0 : GUESTFS_O_NOFOLLOW), 0);
    if (fd < 0) return (int)fd;
    owned = guestfs_owned_fd(fd, scratch);
    S1(NR_close, fd);
    return owned ? 1 : 0;
}

static int guestfs_write_allowed(long dirfd, const char *path, int follow, char *scratch)
{
    const char *slash;
    const char *p;
    u64 parent_len;
    int result;

    if (!path) return 0;
    if (!*path) return guestfs_owned_fd(dirfd, scratch);
    if (follow) {
        result = guestfs_target_owned(dirfd, path, 1, scratch);
        if (result != -GUESTFS_ENOENT) return result > 0;
        if (guestfs_target_owned(dirfd, path, 0, scratch) != -GUESTFS_ENOENT) return 0;
    }
    slash = 0;
    for (p = path; *p; p++) {
        if (*p == '/' && p[1] && p[1] != '/') slash = p;
    }
    if (!slash) return guestfs_owned_fd(dirfd, scratch);
    parent_len = slash == path ? 1 : (u64)(slash - path);
    if (parent_len >= PATH_MAX) return 0;
    memcpy(scratch, path, parent_len);
    scratch[parent_len] = 0;
    result = guestfs_target_owned(dirfd, scratch, 1, scratch);
    if (result >= 0) return result;
    if (result != -GUESTFS_ENOENT) return 0;
    return path[0] == '/' ? guestfs_visible(path) : guestfs_owned_fd(dirfd, scratch);
}

static long guestfs_open(long dirfd, const char *path, long flags, long mode, char *scratch)
{
    const long mutation = GUESTFS_O_CREAT | GUESTFS_O_TRUNC | GUESTFS_O_TMPFILE_BIT;

    if (path && seq(path, "/dev/null") && !(flags & (GUESTFS_O_EXCL | GUESTFS_O_TMPFILE_BIT))) {
        flags &= ~(GUESTFS_O_CREAT | GUESTFS_O_TRUNC);
    }
    if ((flags & (GUESTFS_O_ACCMODE | mutation)) &&
        !(path && pre(path, "/dev/") && host_dev(path + 5) && !(flags & mutation)) &&
        !guestfs_write_allowed(dirfd, path, !(flags & GUESTFS_O_NOFOLLOW), scratch)) {
        return -GUESTFS_EACCES;
    }
    return S4(NR_openat, dirfd, path, flags, mode);
}

static void guestfs_start_in_guest(void)
{
    char cwd[PATH_MAX];

    if (!guestfs_owned_fd(AT_FDCWD, cwd)) S1(NR_chdir, g_root);
}

#endif
