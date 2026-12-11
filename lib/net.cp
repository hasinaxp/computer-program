// ============================================================================
//  net.cp - tcp, udp (ipv4) and unix sockets                  import "net"
//
//      let s = net.tcp_connect("example.com", 80)     // a host name or "1.2.3.4"
//      net.set_timeout(s, 5000)                       // reads / writes give up: ERR(TIMEOUT)
//      net.send_str(s, "GET / HTTP/1.0\r\nHost: example.com\r\n\r\n")
//      let rd = net.reader_of(s)
//      println(rd.read_line())                        // HTTP/1.1 200 OK
//      close(s)
//
//      let srv = net.tcp_listen(8080)                 // a server
//      let c = net.tcp_accept(srv); net.send_str(c, "hi\n"); close(c)
//
//  ADDRESSES                     address { ip, port }: prints as a.b.c.d:port
//      parse_ip("1.2.3.4") -> RESULT<int>     ip_str(ip) -> char *
//      resolve(host) -> RESULT<int>           a name or dotted quad -> an ip
//
//  TCP                           a socket is an fd (int)
//      tcp_listen(port, backlog = 16, host = "0.0.0.0")   port 0: any free port
//      tcp_accept(server) -> RESULT<int>      wait for the next client
//      tcp_connect(host, port, timeout_ms = 0)  > 0: give up after it (ERR(TIMEOUT))
//      close_write(fd)                        send end of input, keep reading
//
//  UDP
//      udp_bind(port = 0, host = "0.0.0.0")
//      send_to(fd, address | host, port, buf, n | str)
//      recv_from(fd, buf, n, address & from) -> RESULT<int>
//      udp_connect(host, port)                one peer only: send_str / recv work
//
//  UNIX SOCKETS                  a stream to a local process, named by a path
//      unix_listen(path, backlog = 16)        accept with tcp_accept
//      unix_connect(path)
//
//  SEND / RECEIVE                OK(0) from a recv: the peer closed
//      send_all(fd, buf, n) send_str(fd, s)   all of it, however many writes
//      recv(fd, buf, n)                       what is there, up to n bytes
//      recv_exact(fd, buf, n)                 exactly n bytes
//      recv_str(fd, max = 4096) recv_line(fd) recv_all(fd)   fresh strings
//
//  READER                        buffered reads: no syscall per byte
//      reader_of(fd, size = 8192) -> reader   frees its buffer at scope exit
//      r.read(buf, n) read_exact(buf, n) read_line() read_all() buffered()
//
//  WAITING
//      poll(pollfd[], n, ms = -1)             pollfd { fd, events, ready }:
//                                             READ / WRITE bits; OK(how many ready)
//      wait_readable(fd, ms = -1) -> RESULT<bool>
//
//  OPTIONS AND INFO
//      set_timeout(fd, ms) set_nodelay set_keepalive set_broadcast
//      set_blocking(fd, on) set_option(fd, level, name, value)
//      peer(fd) local(fd) -> RESULT<address>  sock_port(fd) -> RESULT<int>
//      hostname() -> char *                   this machine's name
//
//  NOTES
//      std's read / write / close work on sockets too. failures are RESULTs:
//      ERR(CLOSED) when the peer closed (never SIGPIPE), ERR(TIMEOUT),
//      ERR(NOT_FOUND) for a host that doesn't resolve. names resolve without
//      libc: dotted quads, localhost, /etc/hosts, then dns to
//      /etc/resolv.conf's nameserver. windows: winsock (ws2_32); std's read
//      / write / close reach recv / send / closesocket through
//      __win_socket_hook, so a socket is used exactly as on linux. no ipv6 yet.
// ============================================================================

import "ds"     // the windows socket set
import "files"  // /etc/hosts, /etc/resolv.conf

// an ipv4 address and port. ip a.b.c.d is (a << 24) | (b << 16) | (c << 8) | d
struct address { int ip; int port }

// println(a): "1.2.3.4:80"
char * __str__(const address & a) => f"{(a.ip >> 24) & 255}.{(a.ip >> 16) & 255}.{(a.ip >> 8) & 255}.{a.ip & 255}:{a.port}"

// ---- addresses --------------------------------------------------------------------

// "1.2.3.4" as an ip; INVALID unless it is exactly four numbers 0..255
RESULT<int> parse_ip(const char * s)
{
    let ip = 0, i = 0
    for (let part = 0; part < 4; part++)
    {
        if (part > 0) { if (s[i] != '.') return ERR(INVALID); i++ }
        let v = 0, digits = 0
        while (s[i] >= '0' && s[i] <= '9' && digits < 4) { v = v * 10 + ((int)s[i] - '0'); i++; digits++ }
        if (digits == 0 || digits > 3 || v > 255) return ERR(INVALID)
        ip = (ip << 8) | v
    }
    if (s[i] != 0) return ERR(INVALID)
    return OK(ip)
}

// an ip as "1.2.3.4" (a fresh string)
char * ip_str(int ip) => f"{(ip >> 24) & 255}.{(ip >> 16) & 255}.{(ip >> 8) & 255}.{ip & 255}"

// a host name (or dotted quad) as an ip. NOT_FOUND when nobody knows it,
// TIMEOUT when the name server doesn't answer
RESULT<int> resolve(const char * host)
{
    RESULT<int> lit = parse_ip(host)
    if (lit) return lit
    let n = len(host)
    if (n == 0 || n > 253) return ERR(INVALID)
    if (__name_eq(host, n, "localhost")) return OK(0x7f000001)
    if (__windows()) return __win_resolve(host)
    let known = __hosts_lookup(host)
    if (known >= 0) return OK(known)
    return __dns_query(host)
}

// ---- tcp --------------------------------------------------------------------------

// listen on a port (0 lets the kernel pick one - read it back with sock_port),
// on every interface or just host's ("127.0.0.1": this machine only).
// OK(the listening socket)
RESULT<int> tcp_listen(int port, int backlog = 16, const char * host = "0.0.0.0")
{
    let ip = resolve(host)?
    let fd = __socket(1)
    if (fd < 0) return os_result(fd)
    int opt[1]
    opt[0] = 1
    if (__windows())                       // SO_EXCLUSIVEADDRUSE: no other socket may take the port. (windows'
        __sockopt(fd, 0xffff, -5, opt, 4)  //   SO_REUSEADDR would let one steal it; rebinding past
    else                                   //   TIME_WAIT, linux's SO_REUSEADDR, is the default there)
        __sockopt(fd, 1, 2, opt, 4)        // SO_REUSEADDR
    char sa[16]
    __sockaddr_in(sa, ip, port)
    let r = __sock_call(49, fd, sa, 16)                             // bind
    if (r >= 0) r = __sock_call(50, fd, backlog)                    // listen
    if (r < 0) { close(fd); return os_result(r) }
    return OK(fd)
}

// block until a client connects; OK(the connection's socket). peer(it) says who
RESULT<int> tcp_accept(int server_fd)
{
    if (!__windows())
    {
        let r = syscall(288, server_fd, 0, 0, 0x80000)              // accept4(SOCK_CLOEXEC)
        while (r == -4) r = syscall(288, server_fd, 0, 0, 0x80000)  // EINTR
        if (r < 0) return ERR(__net_error(r))
        return OK(r)
    }
    let s = __wincall("ws2_32!accept", server_fd, 0, 0)
    if (s == -1) return ERR(__net_error(__wsa_error()))             // INVALID_SOCKET
    __sockets_add(s)
    return OK(s)
}

// connect to host:port (a name or "1.2.3.4"); OK(the socket). timeout_ms > 0
// gives up after that long: ERR(TIMEOUT)
RESULT<int> tcp_connect(const char * host, int port, int timeout_ms = 0)
{
    let ip = resolve(host)?
    let fd = __socket(1)
    if (fd < 0) return os_result(fd)
    char sa[16]
    __sockaddr_in(sa, ip, port)
    let r = timeout_ms > 0 ? __connect_within(fd, sa, timeout_ms) : __sock_call(42, fd, sa, 16)
    if (r < 0) { close(fd); return ERR(__net_error(r)) }
    return OK(fd)
}

// done sending: the peer reads the end of the stream (recv gives 0), while
// this side can still read its reply. close(fd) still frees the socket
RESULT<int> close_write(int fd) => os_result(__sock_call(48, fd, 1))   // shutdown(SHUT_WR)

// ---- unix sockets: a stream to another process, named by a file path ----------------

// a sockaddr_un for path: its length, or 0 when the path is too long
int __sockaddr_un(char * sa, const char * path)
{
    let n = len(path)
    memset(sa, 0, 110)
    if (n == 0 || n > 107) return 0
    sa[0] = 1                                       // AF_UNIX
    memcpy(sa + 2, path, n)
    return 2 + n + 1
}

// listen on the socket file path (it must not exist yet: delete a stale
// one first). accept clients with tcp_accept. OK(the listening
// socket). linux, and windows 10 (1803) on
RESULT<int> unix_listen(const char * path, int backlog = 16)
{
    char sa[110]
    let n = __sockaddr_un(sa, path)
    if (n == 0) return ERR(INVALID)
    let fd = __socket(1, 1)
    if (fd < 0) return os_result(fd)
    let r = __sock_call(49, fd, sa, n)                              // bind
    if (r >= 0) r = __sock_call(50, fd, backlog)                    // listen
    if (r < 0) { close(fd); return os_result(r) }
    return OK(fd)
}

// connect to the unix socket at path; OK(the socket)
RESULT<int> unix_connect(const char * path)
{
    char sa[110]
    let n = __sockaddr_un(sa, path)
    if (n == 0) return ERR(INVALID)
    let fd = __socket(1, 1)
    if (fd < 0) return os_result(fd)
    let r = __sock_call(42, fd, sa, n)
    if (r < 0) { close(fd); return ERR(__net_error(r)) }
    return OK(fd)
}

// this machine's name (a fresh string)
char * hostname()
{
    char buf[400]
    memset(buf, 0, 400)
    if (__windows())
    {
        __winsock_init()
        __wincall("ws2_32!gethostname", buf, 256)
        return to_str(buf)
    }
    syscall(63, buf)                                // uname: nodename is its 2nd 65 byte field
    return to_str(buf + 65)
}

// ---- udp --------------------------------------------------------------------------

// a udp socket bound to port (0: any free port) on every interface or host's
RESULT<int> udp_bind(int port = 0, const char * host = "0.0.0.0")
{
    let ip = resolve(host)?
    let fd = __socket(2)
    if (fd < 0) return os_result(fd)
    char sa[16]
    __sockaddr_in(sa, ip, port)
    let r = __sock_call(49, fd, sa, 16)                             // bind
    if (r < 0) { close(fd); return os_result(r) }
    return OK(fd)
}

// a udp socket that talks to host:port only: send_str / send_all / recv
// work on it, and datagrams from anyone else are dropped
RESULT<int> udp_connect(const char * host, int port)
{
    let ip = resolve(host)?
    let fd = __socket(2)
    if (fd < 0) return os_result(fd)
    char sa[16]
    __sockaddr_in(sa, ip, port)
    let r = __sock_call(42, fd, sa, 16)                             // connect: sets the peer
    if (r < 0) { close(fd); return ERR(__net_error(r)) }
    return OK(fd)
}

// one datagram of n bytes from buf to `to`; OK(n)
RESULT<int> send_to(int fd, address to, const char * buf, int n)
{
    char sa[16]
    __sockaddr_in(sa, to.ip, to.port)
    int r = 0
    if (__windows())
    {
        r = __i32(__wincall("ws2_32!sendto", fd, buf, n, 0, sa, 16))
        if (r < 0) r = __wsa_error()
    }
    else
    {
        r = syscall(44, fd, buf, n, 0x4000, sa, 16)                 // sendto, MSG_NOSIGNAL
        while (r == -4) r = syscall(44, fd, buf, n, 0x4000, sa, 16)
    }
    if (r < 0) return ERR(__net_error(r))
    return OK(r)
}

// one datagram to host:port (a name or "1.2.3.4")
RESULT<int> send_to(int fd, const char * host, int port, const char * buf, int n)
{
    address to = {0}
    to.ip = resolve(host)?
    to.port = port
    return send_to(fd, to, buf, n)
}
// the string s as one datagram
RESULT<int> send_to(int fd, const char * host, int port, const char * s) => send_to(fd, host, port, s, len(s))

// wait for one datagram: up to n bytes of it into buf (the rest is lost),
// its sender into from. OK(bytes)
RESULT<int> recv_from(int fd, char * buf, int n, address & from)
{
    char sa[16]
    int salen[1]
    salen[0] = 16
    memset(sa, 0, 16)
    int r = 0
    if (__windows())
    {
        r = __i32(__wincall("ws2_32!recvfrom", fd, buf, n, 0, sa, salen))
        if (r < 0) { r = __wsa_error(); if (r == -90) r = n }      // WSAEMSGSIZE: cut to n, as on linux
    }
    else
    {
        r = syscall(45, fd, buf, n, 0, sa, salen)                   // recvfrom
        while (r == -4) r = syscall(45, fd, buf, n, 0, sa, salen)
    }
    if (r < 0) return ERR(__net_error(r))
    from = __from_sockaddr(sa)
    return OK(r)
}

// ---- socket options and state ---------------------------------------------------

// reads and writes on fd give up after ms milliseconds with ERR(TIMEOUT); 0: never
RESULT<int> set_timeout(int fd, int ms)
{
    int r = 0
    if (__windows())
    {
        int v[1]
        v[0] = ms
        r = __sockopt(fd, 0xffff, 0x1006, v, 4)                     // SO_RCVTIMEO (a DWORD of ms)
        if (r >= 0) r = __sockopt(fd, 0xffff, 0x1005, v, 4)         // SO_SNDTIMEO
    }
    else
    {
        int tv[2]                                                   // struct timeval
        tv[0] = ms / 1000
        tv[1] = (ms % 1000) * 1000
        r = __sockopt(fd, 1, 20, tv, 16)                            // SO_RCVTIMEO
        if (r >= 0) r = __sockopt(fd, 1, 21, tv, 16)                // SO_SNDTIMEO
    }
    return os_result(r)
}

// tcp: send small writes at once instead of batching them (Nagle off)
RESULT<int> set_nodelay(int fd, bool on = true)
{
    int v[1]
    v[0] = on ? 1 : 0
    return os_result(__sockopt(fd, 6, 1, v, 4))                     // IPPROTO_TCP, TCP_NODELAY
}

// raw setsockopt with an int value (linux numbers: level 1 is SOL_SOCKET,
// 6 IPPROTO_TCP). windows: SOL_SOCKET is 0xffff and its options differ
RESULT<int> set_option(int fd, int level, int name, int value)
{
    int v[1]
    v[0] = value
    return os_result(__sockopt(fd, level, name, v, 4))
}

// tcp: probe an idle connection so a dead peer is noticed
RESULT<int> set_keepalive(int fd, bool on = true) => __windows() ? set_option(fd, 0xffff, 8, on ? 1 : 0) : set_option(fd, 1, 9, on ? 1 : 0)
// udp: allow sending to a broadcast address (255.255.255.255)
RESULT<int> set_broadcast(int fd, bool on = true) => __windows() ? set_option(fd, 0xffff, 0x20, on ? 1 : 0) : set_option(fd, 1, 6, on ? 1 : 0)

// blocking (the default) or not: a call that would wait then fails at once
// with ERR(TIMEOUT); poll tells when to try again
void set_blocking(int fd, bool on)
{
    if (__windows())
    {
        int mode[1]
        mode[0] = on ? 0 : 1
        __wincall("ws2_32!ioctlsocket", fd, 0x8004667e, mode)     // FIONBIO
        return
    }
    let fl = syscall(72, fd, 3, 0)                                  // F_GETFL
    syscall(72, fd, 4, on ? fl & ~0x800 : fl | 0x800)               // F_SETFL, O_NONBLOCK
}

// ---- poll: wait on many sockets ---------------------------------------------------

define READ  1      // pollfd.events / .ready: something to read (data, a client, a close)
define WRITE 4      // room to write (a connect finished)

// one socket to watch: events is READ, WRITE or both; poll sets ready
struct pollfd { int fd; int events; int ready }

// wait up to timeout_ms (-1: forever) until one of fds[0..n) is ready.
// OK(how many are), OK(0) on the timeout. a closed or failed socket is ready
// for READ (and WRITE when watched): reading it tells what happened
RESULT<int> poll(pollfd * fds, int n, int timeout_ms = -1)
{
    let win = __windows()
    let raw = (int *)alloc(16 * n + 16)            // WSAPOLLFD: 16 bytes; struct pollfd: 8
    for (let i = 0; i < n; i++)
    {
        let ev = fds[i].events
        if (win) { raw[2 * i] = fds[i].fd; raw[2 * i + 1] = ((ev & READ) != 0 ? 0x100 : 0) | ((ev & WRITE) != 0 ? 0x10 : 0) }
        else raw[i] = (fds[i].fd & 0xffffffff) | ((ev & 5) << 32)
    }
    int r = 0
    if (win)
    {
        r = __i32(__wincall("ws2_32!WSAPoll", raw, n, timeout_ms))
        if (r < 0) r = __wsa_error()
    }
    else
    {
        r = syscall(7, raw, n, timeout_ms)
        while (r == -4) r = syscall(7, raw, n, timeout_ms)          // EINTR
    }
    for (let i = 0; i < n && r >= 0; i++)
    {
        let rev = win ? (raw[2 * i + 1] >> 16) & 0xffff : (raw[i] >> 48) & 0xffff
        let rd = win ? 0x103 : 25                  // readable, hung up, error
        let wr = win ? 0x11 : 12                   // writable, error
        fds[i].ready = ((rev & rd) != 0 ? READ : 0) | ((rev & wr) != 0 ? WRITE : 0)
        fds[i].ready &= fds[i].events | READ
    }
    free((char *)raw)
    if (r < 0) return ERR(__net_error(r))
    return OK(r)
}

// wait up to timeout_ms (-1: forever) until fd has something to read - data,
// a connection to accept, or the peer's close. OK(false) when time ran out
RESULT<bool> wait_readable(int fd, int timeout_ms = -1)
{
    pollfd p = {0}
    p.fd = fd
    p.events = READ
    int r = poll(&p, 1, timeout_ms)?
    return OK(r > 0)
}

// who fd is connected to
RESULT<address> peer(int fd) => __name_of(52, fd)                    // getpeername
// fd's own address and port
RESULT<address> local(int fd) => __name_of(51, fd)                   // getsockname

// the local port of a socket (after tcp_listen(0) / udp_bind(0))
RESULT<int> sock_port(int fd)
{
    address a = local(fd)?
    return OK(a.port)
}

// ---- send / receive -----------------------------------------------------------------

// send all n bytes of buf, however many writes that takes; OK(n)
RESULT<int> send_all(int fd, const char * buf, int n)
{
    let done = 0
    while (done < n)
    {
        let k = __windows() ? write(fd, buf + done, n - done)
                            : syscall(44, fd, buf + done, n - done, 0x4000, 0, 0)   // MSG_NOSIGNAL
        if (k == -4) continue                                       // EINTR
        if (k < 0) return ERR(__net_error(k))
        if (k == 0) return ERR(CLOSED)
        done += k
    }
    return OK(n)
}

// send all of s; OK(its length)
RESULT<int> send_str(int fd, const char * s) => send_all(fd, s, len(s))

// up to n bytes into buf as they arrive: OK(how many), OK(0) once the peer
// has closed the connection
RESULT<int> recv(int fd, char * buf, int n)
{
    let r = read(fd, buf, n)
    while (r == -4) r = read(fd, buf, n)                            // EINTR
    if (r < 0) return ERR(__net_error(r))
    return OK(r)
}

// exactly n bytes into buf (a fixed size message); CLOSED if the peer closes first
RESULT<int> recv_exact(int fd, char * buf, int n)
{
    let done = 0
    while (done < n)
    {
        int k = recv(fd, buf + done, n - done)?
        if (k == 0) return ERR(CLOSED)
        done += k
    }
    return OK(n)
}

// what one read gives, as a fresh string. CLOSED when the peer has closed
RESULT<char *> recv_str(int fd, int max = 4096)
{
    let buf = alloc(max + 1)
    RESULT<int> r = recv(fd, buf, max)
    if (!r) { free(buf); return ERR(r.error()) }
    int n = r
    if (n == 0) { free(buf); return ERR(CLOSED) }
    buf[n] = '\0'
    return OK(buf)
}

// the next line without its "\n" / "\r\n", a fresh string. CLOSED when the
// peer has closed before sending anything more. reads a byte at a time, so
// what follows the line stays in the socket for the next call
RESULT<char *> recv_line(int fd)
{
    __sb_t b = {0}
    char c = 0
    let got = false
    for (;;)
    {
        RESULT<int> r = recv(fd, &c, 1)
        if (!r) { __sb_drop(b); return ERR(r.error()) }
        int n = r
        if (n == 0) break
        got = true
        if (c == '\n') break
        __sb_char(b, c)
    }
    if (!got) { __sb_drop(b); return ERR(CLOSED) }
    if (b.len > 0 && __sb_view(b)[b.len - 1] == '\r') b.len--
    return OK(__sb_finish(b))
}

// everything until the peer closes the connection (a fresh string)
RESULT<char *> recv_all(int fd)
{
    __sb_t b = {0}
    char chunk[4096]
    for (;;)
    {
        RESULT<int> r = recv(fd, chunk, 4096)
        if (!r) { __sb_drop(b); return ERR(r.error()) }
        int n = r
        if (n == 0) break
        __sb_put(b, chunk, n)
    }
    return OK(__sb_finish(b))
}

// ---- reader: buffered receiving ---------------------------------------------------
//     let r = net.reader_of(fd)
//     let status = r.read_line()            // "HTTP/1.1 200 OK"
//     r.read_exact(buf, 512)
// reads big chunks and hands them out, so lines cost no syscall per byte.
// what it has buffered is gone from the socket: read through it from then on.
// it frees its buffer at scope exit (the socket stays open)

struct reader { int fd; char * buf; int at; int end; int cap }

void _on_destroy(reader & r) { free(r.buf) }

// a reader over fd (size: the first buffer; it grows for long lines)
reader reader_of(int fd, int size = 8192)
{
    reader r = {0}
    r.fd = fd
    r.cap = size < 16 ? 16 : size
    r.buf = alloc(r.cap)
    return r
}

// how many bytes are buffered (read them without waiting)
int buffered(const reader & r) => r.end - r.at

// one more recv into the buffer: OK(bytes added), OK(0) at the peer's close
RESULT<int> __fill(reader & r)
{
    if (r.at == r.end) { r.at = 0; r.end = 0 }
    if (r.end == r.cap && r.at > 0)                 // compact
    {
        memmove(r.buf, r.buf + r.at, r.end - r.at)
        r.end -= r.at
        r.at = 0
    }
    if (r.end == r.cap) { r.cap *= 2; r.buf = realloc(r.buf, r.cap) }
    int n = recv(r.fd, r.buf + r.end, r.cap - r.end)?
    r.end += n
    return OK(n)
}

// up to n bytes: buffered ones first, else one recv. OK(0) at the peer's close
RESULT<int> read(reader & r, char * buf, int n)
{
    if (r.at == r.end)
    {
        int got = __fill(r)?
        if (got == 0) return OK(0)
    }
    let k = r.end - r.at < n ? r.end - r.at : n
    memcpy(buf, r.buf + r.at, k)
    r.at += k
    return OK(k)
}

// exactly n bytes; CLOSED if the peer closes first
RESULT<int> read_exact(reader & r, char * buf, int n)
{
    let done = 0
    while (done < n)
    {
        int k = read(r, buf + done, n - done)?
        if (k == 0) return ERR(CLOSED)
        done += k
    }
    return OK(n)
}

// the next line without "\n" / "\r\n", a fresh string. CLOSED when the peer
// has closed with nothing more; the last line may lack its "\n". a line
// longer than max is INVALID
RESULT<char *> read_line(reader & r, int max = 1 << 20)
{
    let scanned = 0                                 // bytes after r.at known to hold no \n
    for (;;)
    {
        for (let i = r.at + scanned; i < r.end; i++)
        {
            if (r.buf[i] != '\n') continue
            let n = i - r.at
            if (n > 0 && r.buf[i - 1] == '\r') n--
            let line = substr(r.buf, r.at, n)
            r.at = i + 1
            return OK(line)
        }
        scanned = r.end - r.at
        if (scanned > max) return ERR(INVALID)
        int got = __fill(r)?
        if (got > 0) continue
        if (r.at == r.end) return ERR(CLOSED)
        let rest = substr(r.buf, r.at, r.end - r.at)
        r.at = r.end
        return OK(rest)
    }
    return ERR(CLOSED)
}

// everything until the peer closes (a fresh string; its length: len, or
// count it yourself for binary data with read)
RESULT<char *> read_all(reader & r)
{
    __sb_t b = {0}
    for (;;)
    {
        if (r.at < r.end) { __sb_put(b, r.buf + r.at, r.end - r.at); r.at = r.end }
        RESULT<int> got = __fill(r)
        if (!got) { __sb_drop(b); return ERR(got.error()) }
        int k = got
        if (k == 0) break
    }
    return OK(__sb_finish(b))
}

// ---- helpers ---------------------------------------------------------------------------

// fill a 16 byte sockaddr_in: family AF_INET, big endian port and ip
void __sockaddr_in(char * sa, int ip, int port)
{
    memset(sa, 0, 16)
    sa[0] = 2                          // AF_INET (little endian u16)
    sa[2] = (char)(port >> 8)          // port, network byte order
    sa[3] = (char)(port & 255)
    for (let i = 0; i < 4; i++) sa[4 + i] = (char)(ip >> (24 - 8 * i))
}

address __from_sockaddr(const char * sa)
{
    address a = {0}
    a.ip = __be(sa, 4, 4)
    a.port = __be(sa, 2, 2)
    return a
}

int __be(const char * b, int at, int n)   // the big endian n byte number at b + at
{
    int v = 0
    for (let i = 0; i < n; i++) v = (v << 8) | (b[at + i] & 255)
    return v
}

// getsockname (51) / getpeername (52) as an address
RESULT<address> __name_of(int nr, int fd)
{
    char sa[16]
    int salen[1]
    salen[0] = 16
    let r = __sock_call(nr, fd, sa, salen)
    if (r < 0) return ERR(__net_error(r))
    return OK(__from_sockaddr(sa))
}

// a socket error as an ERROR: EAGAIN after a timeout is TIMEOUT
ERROR __net_error(int r) => r == -11 ? TIMEOUT : os_error(r)

// the n bytes at p equal name, ignoring case
bool __name_eq(const char * p, int n, const char * name)
{
    for (let i = 0; i < n; i++)
    {
        let a = (int)p[i], b = (int)name[i]
        if (b == 0) return false
        if (a >= 'A' && a <= 'Z') a += 32
        if (b >= 'A' && b <= 'Z') b += 32
        if (a != b) return false
    }
    return name[n] == 0
}

// host's ip in /etc/hosts, or -1
int __hosts_lookup(const char * host)
{
    RESULT<char *> text = files.read("/etc/hosts")
    if (!text) return -1
    char * t = text
    let found = -1
    let line = 0
    while (t[line] != 0 && found < 0)
    {
        let end = line                                  // the line up to a # comment
        while (t[end] != 0 && t[end] != '\n' && t[end] != '#') end++
        let next = end
        while (t[next] != 0 && t[next] != '\n') next++
        let ip = -1                                     // the line's address (-2: not ipv4)
        let at = line
        while (found < 0)
        {
            while (at < end && (t[at] == ' ' || t[at] == '\t' || t[at] == '\r')) at++
            if (at == end) break
            let w = at
            while (at < end && t[at] != ' ' && t[at] != '\t' && t[at] != '\r') at++
            if (ip == -1)
            {
                let c = t[at]
                t[at] = 0
                ip = or_else(parse_ip(t + w), -2)
                t[at] = c
            }
            else if (ip >= 0 && __name_eq(t + w, at - w, host)) found = ip
        }
        line = t[next] == 0 ? next : next + 1
    }
    free(t)
    return found
}

// the first ipv4 nameserver in /etc/resolv.conf (127.0.0.1 without one)
int __nameserver()
{
    RESULT<char *> text = files.read("/etc/resolv.conf")
    if (!text) return 0x7f000001
    char * t = text
    let ip = 0
    for (let i = 0; t[i] != 0 && ip == 0; i++)
    {
        if ((i > 0 && t[i - 1] != '\n') || !starts_with(t + i, "nameserver")) continue
        let a = i + 10
        while (t[a] == ' ' || t[a] == '\t') a++
        let e = a
        while (t[e] != 0 && t[e] != '\n' && t[e] != ' ' && t[e] != '\t' && t[e] != '\r') e++
        let c = t[e]
        t[e] = 0
        ip = or_else(parse_ip(t + a), 0)
        t[e] = c
    }
    free(t)
    return ip == 0 ? 0x7f000001 : ip
}

// ask the name server for host's A record (udp, two tries of 2 s each)
RESULT<int> __dns_query(const char * host)
{
    char q[300]                                     // header, name (<= 255), type, class
    memset(q, 0, 300)
    let id = ((int)q >> 4) & 0xffff
    q[0] = (char)(id >> 8)
    q[1] = (char)(id & 255)
    q[2] = 1                                        // recursion desired
    q[5] = 1                                        // one question
    let n = 12, label = 12                          // name: length prefixed labels, then 0
    for (let i = 0; ; i++)
    {
        let c = host[i]
        if (c != '.' && c != 0) { n++; q[n] = c; continue }
        let l = n - label
        if (l == 0 && c == 0 && label > 12) break   // "example.com.": the dot ends it
        if (l == 0 || l > 63) return ERR(INVALID)
        q[label] = (char)l
        n++
        label = n
        if (c == 0) break
    }
    q[n] = 0                                        // the root label
    q[n + 2] = 1                                    // type A
    q[n + 4] = 1                                    // class IN
    n += 5

    let fd = udp_bind(0)?
    set_timeout(fd, 2000)
    address server = {0}
    server.ip = __nameserver()
    server.port = 53
    char r[512]
    for (let attempt = 0; attempt < 2; attempt++)
    {
        if (!send_to(fd, server, q, n)) break
        for (;;)
        {
            address from = {0}
            RESULT<int> got = recv_from(fd, r, 512, from)
            if (!got) break                         // timed out: ask again
            int k = got
            if (from.ip != server.ip || k < n || __be(r, 0, 2) != id) continue   // not our answer
            close(fd)
            return __dns_answer(r, k, n)
        }
    }
    close(fd)
    return ERR(TIMEOUT)
}

// the first A record of a dns reply r (got bytes; the question ends at qend)
RESULT<int> __dns_answer(const char * r, int got, int qend)
{
    if ((r[3] & 15) != 0) return ERR(NOT_FOUND)     // rcode: no such name, server failure
    let answers = __be(r, 6, 2)
    let at = qend                                   // the reply repeats our question
    for (let k = 0; k < answers; k++)
    {
        while (at < got)                            // the record's name
        {
            let b = r[at] & 255
            if (b == 0) { at++; break }
            if (b >= 0xc0) { at += 2; break }       // a pointer to an earlier name
            at += b + 1
        }
        if (at + 10 > got) break
        let type = __be(r, at, 2), size = __be(r, at + 8, 2)
        at += 10
        if (at + size > got) break
        if (type == 1 && size == 4) return OK(__be(r, at, 4))
        at += size                                  // a CNAME and the like: the A follows
    }
    return ERR(NOT_FOUND)
}

// winsock's getaddrinfo for an ipv4 address
RESULT<int> __win_resolve(const char * host)
{
    __winsock_init()
    int hints[6] = {0}                              // struct addrinfo
    hints[0] = 2 << 32                              // ai_family = AF_INET
    int res = 0
    let rc = __i32(__wincall("ws2_32!getaddrinfo", host, 0, hints, &res))
    if (rc == 11002) return ERR(TIMEOUT)            // WSATRY_AGAIN
    if (rc != 0 || res == 0) return ERR(NOT_FOUND)
    let sa = (char *)(*(int *)((char *)res + 32))   // ai_addr
    let ip = __be(sa, 4, 4)
    __wincall("ws2_32!freeaddrinfo", res)
    return OK(ip)
}

// ---- the system calls ---------------------------------------------------------------

// a new ipv4 socket: kind 1 tcp, 2 udp. or a negative error
int __socket(int kind, int family = 2)
{
    if (!__windows()) return syscall(41, family, kind | 0x80000, 0)   // socket(AF_INET / AF_UNIX, type | SOCK_CLOEXEC, 0)
    __winsock_init()
    let proto = family == 1 ? 0 : kind == 1 ? 6 : 17
    let s = __wincall("ws2_32!WSASocketW", family, kind, proto, 0, 0, 0x80)  // IPPROTO_TCP / UDP,
    if (s == -1) return __wsa_error()                               //   WSA_FLAG_NO_HANDLE_INHERIT
    __sockets_add(s)
    return s
}

// bind (49) / listen (50) / connect (42) / getsockname (51) / getpeername (52)
// / shutdown (48): the linux syscall, or the winsock function of the same
// name. 0, or a negative error
int __sock_call(int nr, int fd, char * a, int b)
{
    if (!__windows()) return syscall(nr, fd, a, b)
    int r = 0
    if (nr == 49)      r = __wincall("ws2_32!bind", fd, a, b)
    else if (nr == 50) r = __wincall("ws2_32!listen", fd, a)     // a: the backlog
    else if (nr == 48) r = __wincall("ws2_32!shutdown", fd, a)   // a: how
    else if (nr == 42) r = __wincall("ws2_32!connect", fd, a, b)
    else if (nr == 51) r = __wincall("ws2_32!getsockname", fd, a, b)
    else if (nr == 52) r = __wincall("ws2_32!getpeername", fd, a, b)
    if (__i32(r) != 0) return __wsa_error()                       // SOCKET_ERROR
    return 0
}
int __sock_call(int nr, int fd, int a) => __sock_call(nr, fd, (char *)a, 0)
int __sock_call(int nr, int fd, char * a, int * b) => __sock_call(nr, fd, a, (int)b)

// setsockopt: 0 or a negative error
int __sockopt(int fd, int level, int opt, int * v, int n)
{
    if (!__windows()) return syscall(54, fd, level, opt, v, n)
    if (__i32(__wincall("ws2_32!setsockopt", fd, level, opt, v, n)) != 0) return __wsa_error()
    return 0
}

// poll one socket for reading (or writing): > 0 ready, 0 timed out, < 0 an error
int __poll(int fd, bool for_write, int ms)
{
    pollfd p = {0}
    p.fd = fd
    p.events = for_write ? WRITE : READ
    RESULT<int> r = poll(&p, 1, ms)
    if (!r) return -5
    return r
}

// connect, giving up after ms: 0 or a negative error (-110 on the timeout)
int __connect_within(int fd, char * sa, int ms)
{
    set_blocking(fd, false)
    let r = __sock_call(42, fd, sa, 16)
    if (r == -115 || r == -11)                      // EINPROGRESS / WSAEWOULDBLOCK
    {
        r = __poll(fd, true, ms)                    // writable: connected, or failed
        if (r == 0) r = -110                        // ETIMEDOUT
        else if (r > 0)
        {
            int err[1] = {0}                        // SO_ERROR: why it failed, or 0
            int size[1]
            size[0] = 4
            if (__windows())
            {
                __wincall("ws2_32!getsockopt", fd, 0xffff, 0x1007, err, size)
                r = __u32(err[0]) == 0 ? 0 : __wsa_code(__u32(err[0]))
            }
            else
            {
                syscall(55, fd, 1, 4, err, size)
                r = -(err[0] & 0xffffffff)
            }
        }
    }
    set_blocking(fd, true)
    return r
}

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
int __wsa_error() => __wsa_code(__u32(__wincall("ws2_32!WSAGetLastError")))

// a winsock error code as a negative linux errno
int __wsa_code(int code)
{
    if (code == 10004) return -4                    // EINTR
    if (code == 10013) return -13                   // EACCES
    if (code == 10022) return -22                   // EINVAL
    if (code == 10024) return -24                   // EMFILE
    if (code == 10035) return -11                   // EAGAIN (WSAEWOULDBLOCK)
    if (code == 10038) return -88                   // ENOTSOCK
    if (code == 10040) return -90                   // EMSGSIZE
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
