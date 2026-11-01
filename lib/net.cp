// ============================================================================
//  net.cp - tcp/ip networking over raw linux syscalls
//
//      include "net"
//
//  ipv4 tcp sockets: listen, accept, connect, plus small send/recv helpers.
//  builds sockaddr_in structures by hand - there is no libc resolver here,
//  so addresses are dotted quads like "127.0.0.1". linux target only.
// ============================================================================

include "std"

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

// listen on a port (0 lets the kernel pick one - read it back with sock_port)
int tcp_listen(int port, int backlog = 16)
{
    let fd = syscall(41, 2, 1, 0)          // socket(AF_INET, SOCK_STREAM, 0)
    if (fd < 0) return -1
    int opt[1]
    opt[0] = 1
    syscall(54, fd, 1, 2, opt, 4)          // SO_REUSEADDR
    char sa[16]
    __sockaddr_in(sa, "0.0.0.0", port)
    if (syscall(49, fd, sa, 16) < 0) { close(fd); return -1 }   // bind
    if (syscall(50, fd, backlog) < 0) { close(fd); return -1 }  // listen
    return fd
}

// block until a client connects; returns the connection fd
int tcp_accept(int server_fd) => syscall(43, server_fd, 0, 0)

// connect to ip:port ("127.0.0.1" style addresses)
int tcp_connect(char * ip, int port)
{
    let fd = syscall(41, 2, 1, 0)
    if (fd < 0) return -1
    char sa[16]
    __sockaddr_in(sa, ip, port)
    if (syscall(42, fd, sa, 16) < 0) { close(fd); return -1 }   // connect
    return fd
}

// the local port of a socket (after tcp_listen(0))
int sock_port(int fd)
{
    char sa[16]
    int salen[1]
    salen[0] = 16
    if (syscall(51, fd, sa, salen) < 0) return -1               // getsockname
    return ((int)sa[2] << 8) | (int)sa[3]
}

// ---- send / receive helpers -------------------------------------------------------

int send_str(int fd, char * s) => write(fd, s, len(s))

// one read(), returned as a string (null on error / closed connection)
char * recv_str(int fd, int max = 4096)
{
    let buf = alloc(max + 1)
    let n = read(fd, buf, max)
    if (n <= 0) return null
    buf[n] = '\0'
    return buf
}

// read until the peer closes the connection
char * recv_all(int fd)
{
    let out = ""
    for (;;)
    {
        let part = recv_str(fd)
        if (part == null) break
        out = concat(out, part)
    }
    return out
}
