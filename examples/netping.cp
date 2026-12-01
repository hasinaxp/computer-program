// tcp networking + threads: a server and client talking in one process.
// (lib/net.cp: raw syscalls on linux, winsock on windows.)

import "net"
import "thread"

void server(int listen_fd)
{
    let client = net.tcp_accept(listen_fd)
    let msg = net.recv_str(client)
    println(f"server got: {msg}")
    net.send_str(client, "pong")
    close(client)
}

int main()
{
    let fd = net.tcp_listen(0)          // port 0: the kernel picks a free one (an error stops the program)
    let port = net.sock_port(fd)

    let t = thread.spawn(server, fd)

    RESULT<int> conn = net.tcp_connect("127.0.0.1", port)
    if (!conn) { println(f"could not connect: {conn.error()}"); return 1 }
    int c = conn
    net.send_str(c, "ping")
    println(f"client got: {net.recv_str(c)}")
    close(c)

    thread.join(t)
    close(fd)
    return 0
}
