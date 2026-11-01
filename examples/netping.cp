// tcp networking + threads: a server and client talking in one process.
// (linux target: lib/net.cp speaks to the kernel directly.)

include "net"
include "thread"

void server(int listen_fd)
{
    let client = tcp_accept(listen_fd)
    let msg = recv_str(client)
    print(f"server got: {msg}")
    send_str(client, "pong")
    close(client)
}

int main()
{
    let fd = tcp_listen(0)          // port 0: the kernel picks a free one
    if (fd < 0) { print("could not listen"); return 1 }
    let port = sock_port(fd)

    let t = spawn(server, fd)

    let c = tcp_connect("127.0.0.1", port)
    if (c < 0) { print("could not connect"); return 1 }
    send_str(c, "ping")
    print(f"client got: {recv_str(c)}")
    close(c)

    join(t)
    close(fd)
    return 0
}
