// ============================================================================
//  files.cp - files, directories and paths                    import "files"
//
//      files.write("notes.txt", "one\n")
//      files.append("notes.txt", "two\n")
//      let text = files.read("notes.txt")          // "one\ntwo\n"
//      files.replace("notes.txt", "two", "2")       // exactly one "two", or an error
//      files.directory.create("out/logs", true)     // with its parents
//      for (let name in files.directory.list(".")) println(name)
//      println(files.path.join("out", "a.txt"), files.path.extension("a.tar.gz"))  // out/a.txt gz
//
//  FILES
//      read(p) -> RESULT<char *>             the whole file
//      write(p, text[, size]) append(p, ..)  create / overwrite, or add to the end
//      replace(p, old, new, all = false)     edit in place: one match unless all
//      open(p, "r" | "w" | "a" | ..) -> RESULT<int>   an fd for std's read / write
//      exists(p) size(p) truncate(p, n) delete(p) copy(a, b) move(a, b)
//      read_lines(p) -> RESULT<vector<char *>>   lines without \n / \r\n
//      temp_dir() -> char *                  temp_file(prefix) -> RESULT<char *>:
//                                            a new empty file only we have
//
//  OPEN FILES                                fds from open
//      sync(fd)                              down to the disk (fsync)
//      lock(fd, exclusive = true, wait = true) unlock(fd)   advisory, between processes
//
//  files.directory
//      exists(p) create(p, all = false) remove(p, all = false)
//      list(p) -> RESULT<vector<char *>>     sorted names in p (no . and ..)
//      walk(p) -> RESULT<vector<char *>>     every path below p
//      current() set_current(p)
//
//  files.path                                path strings:
//      join(a, b) normalize absolute relative(p, base) is_absolute
//      filename basename extension dirname
//                                            what is on disk at a path:
//      exists is_file is_directory is_symlink canonicalize
//      symlink(target, link) link(target, link) (hard) read_link(p)
//      set_modified(p, unix_secs)
//      metadata(p) -> RESULT<metadata_t>     { size mode modified is_* }
//      permissions(p) set_permissions(p, mode)
//
//  NOTES
//      whatever can fail returns a RESULT (OK(0) when there is nothing to
//      report): used as a plain value an error stops the program; or_else,
//      `if (r)`, `?` or a match handle it. returned strings and vectors are
//      fresh: free them (ds.free_all for a vector of names).
//      linux talks to the kernel directly; windows calls kernel32.
// ============================================================================

import "ds"

// what path.metadata tells about a file
struct metadata_t
{
    int  size          // bytes
    int  mode          // permission bits (0644 = 420): files.path.permissions
    int  modified      // unix seconds
    bool is_file
    bool is_directory
    bool is_symlink
}

// ---- helpers ---------------------------------------------------------------

int _bytes(const char * b, int at, int n)   // little endian n byte number at b + at
{
    int v = 0
    for (let i = n - 1; i >= 0; i--) v = (v << 8) | (b[at + i] & 255)
    return v
}

int _win(int ok) => ok != 0 ? 0 : __win_last_error()   // a win32 BOOL as 0 or a negative errno

// stat (follow) or lstat into m: 0 or a negative errno
int _stat(const char * p, bool follow, metadata_t & m)
{
    m = {0}
    if (__windows())
    {
        char d[40]
        let w = __win_wide(p)
        if (w == null) return -22
        let ok = __u32(__wincall("GetFileAttributesExW", w, 0, d))   // WIN32_FILE_ATTRIBUTE_DATA
        free(w)
        if (ok == 0) return __win_last_error()
        let attr = _bytes(d, 0, 4)
        m.is_directory = (attr & 0x10) != 0
        m.is_symlink   = !follow && (attr & 0x400) != 0               // a reparse point
        m.is_file      = !m.is_directory && !m.is_symlink
        m.size         = (_bytes(d, 28, 4) << 32) | _bytes(d, 32, 4)
        m.modified     = _bytes(d, 20, 8) / 10000000 - 11644473600  // FILETIME: 100ns since 1601
        m.mode         = m.is_directory ? 493 : 420                    // 0755 / 0644
        if ((attr & 1) != 0) m.mode &= ~146                            // read only: no w bits
        return 0
    }
    int st[18] = {0}                                                   // struct stat: 144 bytes
    let r = syscall(follow ? 4 : 6, p, st)                             // stat / lstat
    if (r < 0) return r
    let kind = st[3] & 0xf000
    m.size = st[6]
    m.mode = st[3] & 4095
    m.modified = st[11]
    m.is_file = kind == 0x8000
    m.is_directory = kind == 0x4000
    m.is_symlink = kind == 0xa000
    return 0
}

bool _before(const char * a, const char * b)   // byte order, for sorting names
{
    let i = 0
    while (a[i] != 0 && a[i] == b[i]) i++
    return (a[i] & 255) < (b[i] & 255)
}

// ---- whole files -----------------------------------------------------------

// the whole file as a string (a fresh block)
RESULT<char *> read(const char * p)
{
    let fd = open(p)
    if (fd < 0) return ERR(os_error(fd))
    let cap = 1 << 16
    let buf = alloc(cap + 1)
    let total = 0
    for (;;)
    {
        let n = read(fd, buf + total, cap - total)
        if (n == -4) continue                       // EINTR
        if (n < 0) { free(buf); close(fd); return ERR(os_error(n)) }
        if (n == 0) break
        total += n
        if (total == cap) { cap *= 2; buf = realloc(buf, cap + 1) }
    }
    close(fd)
    buf[total] = '\0'
    return OK(buf)
}

// all of content into a fresh fd from open(p, flags, 0644)
RESULT<int> _put(const char * p, int flags, const char * content, int size)
{
    let fd = open(p, flags, 420)
    if (fd < 0) return ERR(os_error(fd))
    let n = size > 0 ? size : len(content), done = 0
    while (done < n)
    {
        let k = write(fd, content + done, n - done)
        if (k == -4) continue                       // EINTR
        if (k <= 0) { close(fd); return ERR(k < 0 ? os_error(k) : OS(5)) }
        done += k
    }
    close(fd)
    return OK(n)
}

// create or replace the file with content: its first size bytes, or up to
// the terminating 0 when size is 0. OK(bytes written)
RESULT<int> write(const char * p, const char * content, int size = 0) => _put(p, 577, content, size)   // creat|wronly|trunc

// the same at the end of the file (created when missing)
RESULT<int> append(const char * p, const char * content, int size = 0) => _put(p, 1089, content, size)  // creat|wronly|append

// edit a file in place, like an llm's edit tool: old must appear exactly
// once (NOT_FOUND when it is missing, INVALID when it is ambiguous), or
// with all = true every occurrence is replaced. OK(occurrences replaced)
RESULT<int> replace(const char * p, const char * old, const char * new, bool all = false)
{
    if (len(old) == 0) return ERR(INVALID)
    let text = read(p)?
    defer free(text)
    let at = index_of(text, old)
    if (at < 0) return ERR(NOT_FOUND)
    if (!all && index_of(text, old, at + 1) >= 0) return ERR(INVALID)
    __sb_t b = {0}
    let from = 0, count = 0, n = len(old)
    while (at >= 0)
    {
        __sb_put(b, text + from, at - from)
        __sb_add(b, new)
        from = at + n
        count++
        at = index_of(text, old, from)
    }
    __sb_add(b, text + from)
    RESULT<int> r = _put(p, 577, b.buf, b.len)
    __sb_drop(b)
    if (!r) return ERR(r.error())
    return OK(count)
}

// fopen style: files.open("log.txt", "a"). modes "r" "w" "a" "r+" "w+" "a+";
// files are created rw-r--r--. OK(the fd), INVALID for an unknown mode
RESULT<int> open(const char * p, const char * mode)
{
    int flags = -1
    if (str_eq(mode, "r"))       flags = 0
    else if (str_eq(mode, "w"))  flags = 577     // O_WRONLY | O_CREAT | O_TRUNC
    else if (str_eq(mode, "a"))  flags = 1089    // O_WRONLY | O_CREAT | O_APPEND
    else if (str_eq(mode, "r+")) flags = 2
    else if (str_eq(mode, "w+")) flags = 578
    else if (str_eq(mode, "a+")) flags = 1090
    if (flags < 0) return ERR(INVALID)
    let fd = open(p, flags, 420)              // 0644
    if (fd < 0) return ERR(os_error(fd))
    return OK(fd)
}

// the file's lines without "\n" / "\r\n" (fresh strings: ds.free_all). a
// last line without its "\n" counts; an empty file has none
RESULT<ds.vector<char *>> read_lines(const char * p)
{
    let text = read(p)?
    defer free(text)
    ds.vector<char *> out = {}
    let from = 0
    for (let i = 0; text[i] != 0; i++)
    {
        if (text[i] != '\n') continue
        let n = i - from
        if (n > 0 && text[i - 1] == '\r') n--
        out.push(substr(text, from, n))
        from = i + 1
    }
    if (text[from] != 0) out.push(to_str(text + from))
    return OK(out)
}

// push what was written to fd down to the disk (fsync / FlushFileBuffers)
RESULT<int> sync(int fd)
{
    if (__windows()) return os_result(_win(__u32(__wincall("FlushFileBuffers", fd))))
    return os_result(syscall(74, fd))
}

// lock an open file against other processes that lock it too (advisory:
// plain reads and writes still go through). exclusive: one holder; else
// shared with other shared lockers. wait = false: an error at once when
// someone else holds it. the lock goes with unlock or close
RESULT<int> lock(int fd, bool exclusive = true, bool wait = true)
{
    if (__windows())
    {
        char ov[32]                                   // OVERLAPPED: from offset 0
        memset(ov, 0, 32)
        let flags = (exclusive ? 2 : 0) | (wait ? 0 : 1)   // LOCKFILE_EXCLUSIVE_LOCK, _FAIL_IMMEDIATELY
        return os_result(_win(__u32(__wincall("LockFileEx", fd, flags, 0, 0xffffffff, 0xffffffff, ov))))
    }
    let op = (exclusive ? 2 : 1) | (wait ? 0 : 4)     // LOCK_EX / LOCK_SH, LOCK_NB
    let r = syscall(73, fd, op)                       // flock
    while (r == -4) r = syscall(73, fd, op)           // EINTR
    return os_result(r)
}

// release lock(fd)
RESULT<int> unlock(int fd)
{
    if (__windows())
    {
        char ov[32]
        memset(ov, 0, 32)
        return os_result(_win(__u32(__wincall("UnlockFileEx", fd, 0, 0xffffffff, 0xffffffff, ov))))
    }
    return os_result(syscall(73, fd, 8))              // LOCK_UN
}

int _temp_seq

// a new empty file in temp_dir() that nobody else has: OK(its path, a
// fresh string), "<prefix>-<random>". delete it when done
RESULT<char *> temp_file(const char * prefix = "tmp")
{
    let dir = temp_dir()
    defer free(dir)
    for (let tries = 0; tries < 100; tries++)
    {
        let x = ((int)now() ^ ((int)&tries << 16)) + __atomic_add(&_temp_seq, 1) * 0x9e3779b97f4a7c15
        let name = f"{dir}/{prefix}-{hex((uint)x & 0xffffffffffffu)}"
        let fd = open(name, 193, 384)                 // O_WRONLY | O_CREAT | O_EXCL, 0600
        if (fd >= 0) { close(fd); return OK(to_str(name)) }
        if (fd != -17) return ERR(os_error(fd))       // EEXIST: try another name
    }
    return ERR(EXISTS)
}

// the directory for temporary files as a fresh string, without a trailing
// separator: $TMPDIR (or /tmp) on linux, GetTempPathW on windows
char * temp_dir()
{
    char * dir = null
    if (__windows())
    {
        char w[2048]
        let n = __u32(__wincall("GetTempPathW", 1024, w))   // units, ending in '\'
        dir = n > 0 && n < 1024 ? __win_utf8(w, n) : to_str(".")
    }
    else
    {
        for (let e = __argv + __argc + 1; *e; e++)
            if (starts_with(*e, "TMPDIR=") && (*e)[7] != 0) dir = to_str(*e + 7)
        if (!dir) dir = to_str("/tmp")
    }
    let n = len(dir)
    if (n > 1 && (dir[n - 1] == '/' || dir[n - 1] == '\\')) dir[n - 1] = 0
    return dir
}

// is there a file (not a directory) at p?
bool exists(const char * p)
{
    metadata_t m
    return _stat(p, true, m) == 0 && !m.is_directory
}

// the file's size in bytes
RESULT<int> size(const char * p)
{
    metadata_t m
    let r = _stat(p, true, m)
    if (r < 0) return ERR(os_error(r))
    return OK(m.size)
}

// cut (or zero extend) the file to n bytes; OK(n)
RESULT<int> truncate(const char * p, int n = 0)
{
    if (!__windows()) { let r = syscall(76, p, n); if (r < 0) return ERR(os_error(r)); return OK(n) }
    let fd = open(p, 2, 0)                                             // O_RDWR
    if (fd < 0) return ERR(os_error(fd))
    let r = seek(fd, n, SEEK_SET)
    if (r >= 0) r = _win(__u32(__wincall("SetEndOfFile", fd)))
    close(fd)
    if (r < 0) return ERR(os_error(r))
    return OK(n)
}

// delete a file (not a directory: files.directory.remove)
RESULT<int> delete(const char * p)
{
    if (!__windows()) return os_result(syscall(87, p))                // unlink
    let w = __win_wide(p)
    let r = _win(__u32(__wincall("DeleteFileW", w)))
    free(w)
    return os_result(r)
}

// copy a file's bytes (and its permissions) over to; OK(bytes copied)
RESULT<int> copy(const char * from, const char * to)
{
    metadata_t m
    let r = _stat(from, true, m)
    if (r < 0) return ERR(os_error(r))
    if (m.is_directory) return ERR(OS(21))                             // EISDIR
    let src = open(from)
    if (src < 0) return ERR(os_error(src))
    let dst = open(to, 577, m.mode)                                    // creat|wronly|trunc
    if (dst < 0) { close(src); return ERR(os_error(dst)) }
    let buf = alloc(65536)
    let total = 0
    for (;;)
    {
        let n = read(src, buf, 65536)
        if (n == -4) continue                                          // EINTR
        if (n <= 0) { r = n; break }
        for (let done = 0; done < n;)
        {
            let k = write(dst, buf + done, n - done)
            if (k == -4) continue
            if (k <= 0) { r = k < 0 ? k : -5; break }
            done += k
        }
        if (r < 0) break
        total += n
    }
    free(buf)
    close(src)
    close(dst)
    if (r < 0) return ERR(os_error(r))
    return OK(total)
}

// move (rename) a file, replacing to; across file systems it is copied
// and the original deleted
RESULT<int> move(const char * from, const char * to)
{
    int r = 0
    if (__windows())
    {
        let a = __win_wide(from), b = __win_wide(to)
        r = _win(__u32(__wincall("MoveFileExW", a, b, 3)))            // REPLACE_EXISTING | COPY_ALLOWED
        free(a)
        free(b)
        return os_result(r)
    }
    r = syscall(82, from, to)                                          // rename
    if (r != -18) return os_result(r)                                  // EXDEV: another file system
    copy(from, to)?
    return delete(from)
}

// ---- files.directory ---------------------------------------------------------

// files.directory: make, remove, list and walk directories; the working directory
submodule directory
{
    // is there a directory at p?
    bool exists(const char * p)
    {
        metadata_t m
        return _stat(p, true, m) == 0 && m.is_directory
    }

    // make the directory; all = true makes its missing parents too (and an
    // existing directory is fine then, like mkdir -p)
    RESULT<int> create(const char * p, bool all = false)
    {
        if (all)
        {
            let n = len(p)
            for (let i = 1; i <= n; i++)
            {
                if (i < n && p[i] != '/' && p[i] != '\\') continue
                let part = substr(p, 0, i)
                defer free(part)
                if (exists(part)) continue
                let r = _mkdir(part)
                if (r < 0 && r != -17) return ERR(os_error(r))
            }
            return OK(0)
        }
        return os_result(_mkdir(p))
    }

    int _mkdir(const char * p)
    {
        if (!__windows()) return syscall(83, p, 511)                   // mkdir 0777 (less the umask)
        let w = __win_wide(p)
        let r = _win(__u32(__wincall("CreateDirectoryW", w, 0)))
        free(w)
        return r
    }

    int _rmdir(const char * p)
    {
        if (!__windows()) return syscall(84, p)
        let w = __win_wide(p)
        let r = _win(__u32(__wincall("RemoveDirectoryW", w)))
        free(w)
        return r
    }

    // remove an empty directory; all = true removes everything in it first
    // (symlinks are removed, not followed)
    RESULT<int> remove(const char * p, bool all = false)
    {
        if (all)
        {
            let names = list(p)?
            defer ds.free_all(names)
            for (let name in names)
            {
                let sub = path.join(p, name)
                defer free(sub)
                metadata_t m
                _stat(sub, false, m)
                if (m.is_directory && !m.is_symlink) remove(sub, true)?
                else if (__windows() && m.is_directory) os_result(_rmdir(sub))?   // a directory link
                else delete(sub)?
            }
        }
        return os_result(_rmdir(p))
    }

    // the names in the directory (no "." or ".."), sorted. fresh strings:
    // ds.free_all(names) gives them back
    RESULT<ds.vector<char *>> list(const char * p)
    {
        ds.vector<char *> out = {}
        if (__windows())
        {
            char d[600]                                                // WIN32_FIND_DATAW
            let pattern = f"{p}/*"
            let w = __win_wide(pattern)
            let h = __wincall("FindFirstFileW", w, d)
            free(w)
            if (h == -1) return ERR(os_error(__win_last_error()))
            for (;;)
            {
                let name = __win_utf8(d + 44, -1)
                if (str_eq(name, ".") || str_eq(name, "..")) free(name)
                else out.push(name)
                if (__u32(__wincall("FindNextFileW", h, d)) == 0) break
            }
            __wincall("FindClose", h)
        }
        else
        {
            let fd = open(p, 65536, 0)                                 // O_RDONLY | O_DIRECTORY
            if (fd < 0) return ERR(os_error(fd))
            let buf = alloc(32768)
            for (;;)
            {
                let n = syscall(217, fd, buf, 32768)                   // getdents64
                if (n < 0) { free(buf); close(fd); ds.free_all(out); return ERR(os_error(n)) }
                if (n == 0) break
                for (let at = 0; at < n; at += _bytes(buf, at + 16, 2))
                {
                    let name = buf + at + 19
                    if (!str_eq(name, ".") && !str_eq(name, "..")) out.push(to_str(name))
                }
            }
            free(buf)
            close(fd)
        }
        ds.sort(out, (char * a, char * b) => _before(a, b))
        return OK(out)
    }

    // every path below p (p/a, p/a/b, ...): each directory before what it
    // holds, sorted by name. symlinked directories are not entered.
    // ds.free_all(paths) gives the strings back
    RESULT<ds.vector<char *>> walk(const char * p)
    {
        ds.vector<char *> out = {}
        RESULT<int> r = _walk(p, out)
        if (!r) { ds.free_all(out); return ERR(r.error()) }
        return OK(out)
    }

    RESULT<int> _walk(const char * p, ds.vector<char *> & out)
    {
        let names = list(p)?
        defer ds.free_all(names)
        for (let name in names)
        {
            let sub = path.join(p, name)
            out.push(sub)
            metadata_t m
            if (_stat(sub, false, m) == 0 && m.is_directory && !m.is_symlink) _walk(sub, out)?
        }
        return OK(0)
    }

    // the working directory, a fresh string
    char * current()
    {
        if (__windows())
        {
            char w[8192]
            let n = __u32(__wincall("GetCurrentDirectoryW", 4096, w))
            return n > 0 && n < 4096 ? __win_utf8(w, n) : to_str(".")
        }
        char buf[4096]
        return syscall(79, buf, 4096) > 0 ? to_str(buf) : to_str(".")  // getcwd
    }

    // change the working directory
    RESULT<int> set_current(const char * p)
    {
        if (!__windows()) return os_result(syscall(80, p))             // chdir
        let w = __win_wide(p)
        let r = _win(__u32(__wincall("SetCurrentDirectoryW", w)))
        free(w)
        return os_result(r)
    }
}

// ---- files.path ----------------------------------------------------------------
// the string functions return fresh strings and never touch the disk.
// '/' separates (on windows '\\' too); results use '/'

// files.path: path strings (join, normalize, filename, ...) and what is at a path (exists, metadata, ...)
submodule path
{
    bool _sep(char c) => c == '/' || (__windows() && c == '\\')

    // "/x", or on windows "C:/x", "C:\\x", "\\\\server"
    bool is_absolute(const char * p)
    {
        if (_sep(p[0])) return true
        return __windows() && p[0] != 0 && p[1] == ':' && _sep(p[2])
    }

    // a / b ("out" + "a.txt" = "out/a.txt"); an absolute b is b itself
    char * join(const char * a, const char * b)
    {
        let n = len(a)
        if (n == 0 || is_absolute(b)) return to_str(b)
        if (_sep(a[n - 1])) return concat(a, b)
        return f"{a}/{b}"
    }

    // "a/./b/../c//d/" -> "a/c/d": "." and repeated separators dropped, ".."
    // taking the part before it away. never empty: "" and "a/.." are "."
    char * normalize(const char * p)
    {
        let root = 0                                                   // "/", "C:/", "C:"
        if (__windows() && p[0] != 0 && p[1] == ':') root = 2
        if (_sep(p[root])) root++
        ds.vector<char *> parts = {}
        let n = len(p)
        for (let i = root; i < n;)
        {
            let j = i
            while (j < n && !_sep(p[j])) j++
            let part = substr(p, i, j - i)
            i = j + 1
            if (len(part) == 0 || str_eq(part, ".")) { free(part); continue }
            if (str_eq(part, "..") && parts.count > 0 && !str_eq(parts.last(), ".."))
            {
                free(part)
                free(parts.pop())
                continue
            }
            if (str_eq(part, "..") && root > 0) { free(part); continue }   // "/.." is "/"
            parts.push(part)
        }
        __sb_t b = {0}
        for (let i = 0; i < root; i++) __sb_char(b, _sep(p[i]) ? '/' : p[i])
        for (let i = 0; i < parts.count; i++)
        {
            if (i > 0) __sb_char(b, '/')
            __sb_add(b, parts[i])
        }
        if (b.len == 0) __sb_char(b, '.')
        ds.free_all(parts)
        return __sb_finish(b)
    }

    // p from the working directory, normalized ("a/../b" -> "/home/me/b")
    char * absolute(const char * p)
    {
        if (is_absolute(p)) return normalize(p)
        let cwd = directory.current()
        let joined = join(cwd, p)
        let r = normalize(joined)
        free(cwd)
        free(joined)
        return r
    }

    // the way from base (the working directory when null) to p:
    // relative("/a/b/c", "/a/d") = "../b/c"
    char * relative(const char * p, const char * base = null)
    {
        let to = absolute(p)
        let cwd = directory.current()
        let from = absolute(base ? base : cwd)
        free(cwd)
        let i = 0, common = 0                                          // the shared leading directories
        while (to[i] != 0 && to[i] == from[i])
        {
            i++
            if (_sep(to[i - 1])) common = i
        }
        if ((to[i] == 0 && (from[i] == 0 || _sep(from[i]))) || (from[i] == 0 && _sep(to[i]))) common = i
        __sb_t b = {0}
        for (let k = common; from[k] != 0; k++)                        // a ".." for every directory left in base
            if (!_sep(from[k]) && (k == common || _sep(from[k - 1]))) { if (b.len > 0) __sb_char(b, '/'); __sb_add(b, "..") }
        let rest = to + common
        while (_sep(*rest)) rest++
        if (*rest != 0) { if (b.len > 0) __sb_char(b, '/'); __sb_add(b, rest) }
        if (b.len == 0) __sb_char(b, '.')
        free(to)
        free(from)
        return __sb_finish(b)
    }

    // the last part: filename("a/b.txt") = "b.txt" (trailing separators ignored)
    char * filename(const char * p)
    {
        let end = len(p)
        while (end > 1 && _sep(p[end - 1])) end--
        let start = end
        while (start > 0 && !_sep(p[start - 1])) start--
        return substr(p, start, end - start)
    }

    // the filename without its extension: basename("a/b.tar.gz") = "b.tar"
    char * basename(const char * p)
    {
        let name = filename(p)
        let dot = len(name) - 1
        while (dot > 0 && name[dot] != '.') dot--
        if (dot > 0) name[dot] = 0                                     // ".bashrc" keeps its name
        return name
    }

    // after the filename's last dot: extension("a/b.tar.gz") = "gz", "" without one
    char * extension(const char * p)
    {
        let name = filename(p)
        let dot = len(name) - 1
        while (dot > 0 && name[dot] != '.') dot--
        let r = dot > 0 ? to_str(name + dot + 1) : to_str("")
        free(name)
        return r
    }

    // the directory part: dirname("a/b.txt") = "a", "b.txt" -> ".", "/x" -> "/"
    char * dirname(const char * p)
    {
        let end = len(p)
        while (end > 1 && _sep(p[end - 1])) end--
        while (end > 0 && !_sep(p[end - 1])) end--
        if (end == 0) return to_str(".")
        while (end > 1 && _sep(p[end - 1])) end--
        return substr(p, 0, end)
    }

    // is there anything (file, directory, ...) at p?
    bool exists(const char * p)
    {
        metadata_t m
        return _stat(p, true, m) == 0
    }

    // size, permissions, modified time and kind (symlinks followed)
    RESULT<metadata_t> metadata(const char * p)
    {
        metadata_t m
        let r = _stat(p, true, m)
        if (r < 0) return ERR(os_error(r))
        return OK(m)
    }

    // the permission bits: 420 (0644) is rw-r--r--. windows only knows read only
    RESULT<int> permissions(const char * p)
    {
        metadata_t m
        let r = _stat(p, true, m)
        if (r < 0) return ERR(os_error(r))
        return OK(m.mode)
    }

    // chmod. windows: no owner write bit (0200) makes it read only
    RESULT<int> set_permissions(const char * p, int mode)
    {
        if (!__windows()) return os_result(syscall(90, p, mode))       // chmod
        let w = __win_wide(p)
        let attr = __u32(__wincall("GetFileAttributesW", w))
        int r = attr == 0xffffffff ? __win_last_error() : 0
        if (r == 0) r = _win(__u32(__wincall("SetFileAttributesW", w, (mode & 128) != 0 ? attr & ~1 : attr | 1)))
        free(w)
        return os_result(r)
    }

    // is p a regular file? (symlinks followed)
    bool is_file(const char * p)      { metadata_t m; return _stat(p, true, m) == 0 && m.is_file }
    // is p a directory? (symlinks followed)
    bool is_directory(const char * p) { metadata_t m; return _stat(p, true, m) == 0 && m.is_directory }
    bool is_symlink(const char * p)   { metadata_t m; return _stat(p, false, m) == 0 && m.is_symlink }   // is p itself a symlink?

    // make link point at target (windows: needs developer mode or admin)
    RESULT<int> symlink(const char * target, const char * link)
    {
        if (!__windows()) return os_result(syscall(88, target, link))
        let t = __win_wide(target), l = __win_wide(link)
        let flags = is_directory(target) ? 3 : 2                       // DIRECTORY, ALLOW_UNPRIVILEGED_CREATE
        let r = _win(__u32(__wincall("CreateSymbolicLinkW", l, t, flags)))
        free(t)
        free(l)
        return os_result(r)
    }

    // a hard link: link_path becomes another name for the file at target
    RESULT<int> link(const char * target, const char * link_path)
    {
        if (!__windows()) return os_result(syscall(86, target, link_path))
        let t = __win_wide(target), l = __win_wide(link_path)
        let r = _win(__u32(__wincall("CreateHardLinkW", l, t, 0)))
        free(t)
        free(l)
        return os_result(r)
    }

    // where the symlink p points, as written in it (a fresh string).
    // windows: the final target, as canonicalize gives it
    RESULT<char *> read_link(const char * p)
    {
        if (__windows()) return canonicalize(p)
        char buf[4096]
        let n = syscall(89, p, buf, 4095)                              // readlink
        if (n < 0) return ERR(os_error(n))
        buf[n] = 0
        return OK(to_str(buf))
    }

    // set the file's modification time, in unix seconds (time.time_unix())
    RESULT<int> set_modified(const char * p, int secs)
    {
        if (__windows())
        {
            let w = __win_wide(p)
            let h = __wincall("CreateFileW", w, 0x100, 7, 0, 3, 0x02000000, 0)   // FILE_WRITE_ATTRIBUTES
            free(w)
            if (h == -1) return os_result(__win_last_error())
            int ft = (secs + 11644473600) * 10000000                  // 100 ns ticks since 1601
            let r = _win(__u32(__wincall("SetFileTime", h, 0, 0, &ft)))
            __wincall("CloseHandle", h)
            return os_result(r)
        }
        int ts[4] = { 0, 1073741822, secs, 0 }                         // atime: UTIME_OMIT
        return os_result(syscall(280, -100, p, ts, 0))                 // utimensat(AT_FDCWD)
    }

    // the real absolute path: symlinks resolved, "." and ".." gone. p must exist
    RESULT<char *> canonicalize(const char * p)
    {
        if (__windows())
        {
            let w = __win_wide(p)
            let h = __wincall("CreateFileW", w, 0, 7, 0, 3, 0x02000000, 0)   // FILE_FLAG_BACKUP_SEMANTICS: directories too
            free(w)
            if (h == -1) return ERR(os_error(__win_last_error()))
            char out[8192]
            let n = __u32(__wincall("GetFinalPathNameByHandleW", h, out, 4096, 0))
            __wincall("CloseHandle", h)
            if (n == 0 || n >= 4096) return ERR(os_error(__win_last_error()))
            let s = __win_utf8(out, n)
            let r = starts_with(s, "\\\\?\\") ? to_str(s + 4) : to_str(s)   // \\?\C:\x -> C:\x
            free(s)
            return OK(r)
        }
        let fd = open(p, 0x200000, 0)                                  // O_PATH: anything, without reading it
        if (fd < 0) return ERR(os_error(fd))
        let proc = f"/proc/self/fd/{fd}"
        char buf[4096]
        let n = syscall(89, proc, buf, 4095)                           // readlink: what the fd really is
        close(fd)
        if (n < 0) return ERR(os_error(n))
        buf[n] = 0
        return OK(to_str(buf))
    }
}
