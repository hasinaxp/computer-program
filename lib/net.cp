// ============================================================================
//  net.cp - tcp/ip networking over raw linux syscalls, or winsock on windows
//
//      import "net"
//
//  ipv4 tcp sockets: listen, accept, connect, plus small send/recv helpers.
//  builds sockaddr_in structures by hand - there is no libc resolver here,
//  so addresses are dotted quads like "127.0.0.1".
//
//  on windows a socket is not a file handle: winsock (ws2_32) makes them and
//  its recv / send / closesocket must read, write and close them. so this
//  file keeps the set of live sockets and installs std's __win_socket_hook,
//  through which std's read / write / close reach those calls - a socket is
//  used exactly as on linux.
// ============================================================================

import "ds"     // the windows socket set


// ---- sockaddr_in construction ---------------------------------------------------

// fill a 16 byte sockaddr_in: family AF_INET, big endian port, dotted quad ip
void __sockaddr_in(char * sa, char * ip, int port)
{
    memset(sa, 0, 16)
    sa[0] = 2                          // AF_INET (little endian u16)
    sa[2] = (char)(port >> 8)          // port, network byte order
    sa[3] = (char)(port & 255)
    let at = 4
    let acc = 0
    for (let i = 0; ; i++)             // parse "a.b.c.d"
    {
        let c = (int)ip[i]
        if (c >= '0' && c <= '9') { acc = acc * 10 + (c - '0'); continue }
        sa[at] = (char)acc
        at++
        acc = 0
        if (c == 0 || at == 8) break
    }
}

// ---- tcp ------------------------------------------------------------------------

// listen on a port (0 lets the kernel pick one - read it back with sock_port).
// OK(the listening socket)
RESULT<int> tcp_listen(int port, int backlog = 16)
{
    let fd = __socket()                    // socket(AF_INET, SOCK_STREAM, 0)
    if (fd < 0) return os_result(fd)
    int opt[1]
    opt[0] = 1
    if (__windows())                       // SO_EXCLUSIVEADDRUSE: no other socket may take the port. (windows'
        __wincall("ws2_32!setsockopt", fd, 0xffff, -5, opt, 4)  //   SO_REUSEADDR would let one steal it; rebinding
    else                                   //   past TIME_WAIT, linux's SO_REUSEADDR, is the default there)
        syscall(54, fd, 1, 2, opt, 4)      // SO_REUSEADDR
    char sa[16]
    __sockaddr_in(sa, "0.0.0.0", port)
    let r = __sock_call(49, fd, sa, 16)                             // bind
    if (r >= 0) r = __sock_call(50, fd, backlog)                    // listen
    if (r < 0) { close(fd); return os_result(r) }
    return OK(fd)
}

// block until a client connects; OK(the connection's socket)
RESULT<int> tcp_accept(int server_fd)
{
    if (!__windows())
    {
        let r = syscall(43, server_fd, 0, 0)
        while (r == -4) r = syscall(43, server_fd, 0, 0)            // EINTR
        return os_result(r)
    }
    let s = __wincall("ws2_32!accept", server_fd, 0, 0)
    if (s == -1) return os_result(__wsa_error())                    // INVALID_SOCKET
    __sockets_add(s)
    return OK(s)
}

// connect to ip:port ("127.0.0.1" style addresses); OK(the socket)
RESULT<int> tcp_connect(char * ip, int port)
{
    let fd = __socket()
    if (fd < 0) return os_result(fd)
    char sa[16]
    __sockaddr_in(sa, ip, port)
    let r = __sock_call(42, fd, sa, 16)                             // connect
    if (r < 0) { close(fd); return os_result(r) }
    return OK(fd)
}

// the local port of a socket (after tcp_listen(0))
RESULT<int> sock_port(int fd)
{
    char sa[16]
    int salen[1]
    salen[0] = 16
    let r = __sock_call(51, fd, sa, salen)                          // getsockname
    if (r < 0) return os_result(r)
    return OK(((int)sa[2] << 8) | (int)sa[3])
}

// ---- send / receive helpers -------------------------------------------------------

// send all of s; OK(its length)
RESULT<int> send_str(int fd, char * s)
{
    let n = len(s), done = 0
    while (done < n)
    {
        let k = write(fd, s + done, n - done)
        if (k == -4) continue                                       // EINTR
        if (k < 0) return ERR(os_error(k))
        done += k
    }
    return OK(n)
}

// one read() as a fresh string. CLOSED when the peer has closed the connection
RESULT<char *> recv_str(int fd, int max = 4096)
{
    let buf = alloc(max + 1)
    let n = read(fd, buf, max)
    while (n == -4) n = read(fd, buf, max)                          // EINTR
    if (n <= 0) { free(buf); return ERR(n == 0 ? CLOSED : os_error(n)) }
    buf[n] = '\0'
    return OK(buf)
}

// read until the peer closes the connection (a fresh string)
RESULT<char *> recv_all(int fd)
{
    let out = to_str("")
    for (;;)
    {
        RESULT<char *> part = recv_str(fd)
        if (!part)
        {
            if (part.error() == CLOSED) return OK(out)
            free(out)
            return ERR(part.error())
        }
        char * p = part
        let more = concat(out, p)
        free(out)
        free(p)
        out = more
    }
    return OK(out)
}

// ---- the system calls ---------------------------------------------------------------

// a new tcp / ipv4 socket, or a negative error
int __socket()
{
    if (!__windows()) return syscall(41, 2, 1, 0)                   // socket(AF_INET, SOCK_STREAM, 0)
    __winsock_init()
    let s = __wincall("ws2_32!WSASocketW", 2, 1, 6, 0, 0, 0x80)     // AF_INET, SOCK_STREAM, IPPROTO_TCP,
    if (s == -1) return __wsa_error()                               //   WSA_FLAG_NO_HANDLE_INHERIT
    __sockets_add(s)
    return s
}

// bind (49) / listen (50) / connect (42) / getsockname (51): the linux
// syscall, or the winsock function of the same name. 0, or a negative error
int __sock_call(int nr, int fd, char * a, int b)
{
    if (!__windows()) return syscall(nr, fd, a, b)
    int r = 0
    if (nr == 49)      r = __wincall("ws2_32!bind", fd, a, b)
    else if (nr == 50) r = __wincall("ws2_32!listen", fd, a)     // a: the backlog
    else if (nr == 42) r = __wincall("ws2_32!connect", fd, a, b)
    else if (nr == 51) r = __wincall("ws2_32!getsockname", fd, a, b)
    if (__i32(r) != 0) return __wsa_error()                       // SOCKET_ERROR
    return 0
}
int __sock_call(int nr, int fd, int a) => __sock_call(nr, fd, (char *)a, 0)
int __sock_call(int nr, int fd, char * a, int * b) => __sock_call(nr, fd, a, (int)b)

// ---- windows: winsock -----------------------------------------------------------------

bool __winsock_ready
ds.hashmap<int, int> __sockets        // the live sockets (a set: the values are unused)
int __sockets_lock

void __sockets_acquire() { while (__atomic_xchg(&__sockets_lock, 1) != 0) {} }
void __sockets_release() { __sockets_lock = 0 }

void __sockets_add(int s)
{
    __sockets_acquire()
    __sockets.set(s, 1)
    __sockets_release()
}

// winsock must be started before its first call. WSAStartup counts its
// calls, so two threads racing here both succeed; nothing is lost.
void __winsock_init()
{
    if (__winsock_ready) return
    char data[408]                                  // WSADATA (x64)
    __wincall("ws2_32!WSAStartup", 0x202, data)     // version 2.2
    __win_socket_hook = __socket_io
    __winsock_ready = true
}

// std's __win_socket_hook: read (0), write (1) or close (2) fd when it is
// one of our sockets
bool __socket_io(int op, int fd, char * buf, int n, int * result)
{
    __sockets_acquire()
    let mine = __sockets.has(fd)
    if (mine && op == 2) __sockets.remove(fd)     // before closing: the handle value may come back
    __sockets_release()
    if (!mine) return false
    if (n > 1 << 30) n = 1 << 30                    // recv / send take an int length
    int r = 0
    if (op == 0)      r = __i32(__wincall("ws2_32!recv", fd, buf, n, 0))
    else if (op == 1) r = __i32(__wincall("ws2_32!send", fd, buf, n, 0))
    else              r = __i32(__wincall("ws2_32!closesocket", fd))
    if (r < 0) r = __wsa_error()                    // SOCKET_ERROR
    *result = r
    return true
}

// the last winsock error (WSAGetLastError) as a negative linux errno
int __wsa_error()
{
    let code = __u32(__wincall("ws2_32!WSAGetLastError"))
    if (code == 10004) return -4                    // EINTR
    if (code == 10013) return -13                   // EACCES
    if (code == 10022) return -22                   // EINVAL
    if (code == 10024) return -24                   // EMFILE
    if (code == 10035) return -11                   // EAGAIN (WSAEWOULDBLOCK)
    if (code == 10038) return -88                   // ENOTSOCK
    if (code == 10048) return -98                   // EADDRINUSE
    if (code == 10049) return -99                   // EADDRNOTAVAIL
    if (code == 10050) return -100                  // ENETDOWN
    if (code == 10051) return -101                  // ENETUNREACH
    if (code == 10053) return -103                  // ECONNABORTED
    if (code == 10054) return -104                  // ECONNRESET
    if (code == 10055) return -105                  // ENOBUFS
    if (code == 10056) return -106                  // EISCONN
    if (code == 10057) return -107                  // ENOTCONN
    if (code == 10058) return -32                   // EPIPE (WSAESHUTDOWN: sending after shutdown)
    if (code == 10060) return -110                  // ETIMEDOUT
    if (code == 10061) return -111                  // ECONNREFUSED
    if (code == 10065) return -113                  // EHOSTUNREACH
    return -5                                       // EIO
}
