// lib/net.cp: tcp / udp on loopback, timeouts, lines, addresses, resolution
import "net"
import "thread"

void server(int lfd)
{
    let c = net.tcp_accept(lfd)
    println(net.recv_line(c), net.recv_line(c))     // "hello" then "world" ("\r\n" dropped)
    char buf[4]
    net.recv_exact(c, buf, 4)
    println(substr(buf, 0, 4))
    net.send_str(c, "line one\nrest of it")
    net.close_write(c)                              // the client's recv_all ends here
    println(net.recv_all(c))                        // what the client sent after its reads
    close(c)
}

int main()
{
    println(net.parse_ip("10.0.0.255"), net.parse_ip("1.2.3"), net.parse_ip("1.2.3.256"), net.parse_ip("1.2.3.4x"))
    println(net.ip_str(0x7f000001), net.resolve("LocalHost"), net.resolve("192.168.1.2"), net.resolve(""))

    let lfd = net.tcp_listen(0, 16, "127.0.0.1")
    let port = net.sock_port(lfd)
    let t = thread.spawn(server, lfd)
    let c = net.tcp_connect("localhost", port, 1000)
    net.set_nodelay(c)
    let me = net.local(c), them = net.peer(c)
    println(them.port == port, net.ip_str(them.ip), me.ip == 0x7f000001)
    net.send_str(c, "hello\nworld\r\nabcd")
    println(net.recv_line(c), net.recv_all(c))
    net.send_str(c, "bye")
    close(c)
    thread.join(t)

    println(net.wait_readable(lfd, 10))               // nobody connecting: false
    net.set_timeout(lfd, 50)
    println(net.tcp_accept(lfd))                      // error: timed out
    close(lfd)
    println(net.tcp_connect("127.0.0.1", port))        // nothing listens there now

    let a = net.udp_bind(0, "127.0.0.1"), b = net.udp_bind()
    net.send_to(b, "127.0.0.1", net.sock_port(a), "ping")
    char buf[64]
    net.address from = {0}
    let n = net.recv_from(a, buf, 64, from)
    println(substr(buf, 0, n), from.port == net.sock_port(b), net.wait_readable(a, 0))
    net.send_to(a, from, "pong", 4)
    println(net.wait_readable(b, 1000), net.recv_from(b, buf, 64, from), from.port == net.sock_port(a))
    net.set_timeout(b, 30)
    println(net.recv_from(b, buf, 64, from))           // error: timed out
    net.pollfd ps[2]
    ps[0].fd = a
    ps[0].events = net.READ
    ps[1].fd = b
    ps[1].events = net.READ | net.WRITE
    println(net.poll(ps, 2, 0), ps[0].ready, ps[1].ready)   // b can write
    net.send_to(b, "127.0.0.1", net.sock_port(a), "x")
    println(net.poll(ps, 2, 1000), ps[0].ready == net.READ)
    close(a)
    close(b)
    return 0
}
