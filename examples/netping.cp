// tcp networking + threads: a server and client talking in one process.
// (linux target: lib/net.cp speaks to the kernel directly.)

import "net"
import "thread"

void server(int listen_fd)
{
    let client = net.tcp_accept(listen_fd)
    let msg = net.recv_str(client)
    print(f"server got: {msg}")
    net.send_str(client, "pong")
    close(client)
}

int main()
{
    let fd = net.tcp_listen(0)          // port 0: the kernel picks a free one
    if (fd < 0) { print("could not listen"); return 1 }
    let port = net.sock_port(fd)

    let t = thread.spawn(server, fd)

    let c = net.tcp_connect("127.0.0.1", port)
    if (c < 0) { print("could not connect"); return 1 }
    net.send_str(c, "ping")
    print(f"client got: {net.recv_str(c)}")
    close(c)

    thread.join(t)
    close(fd)
    return 0
}
