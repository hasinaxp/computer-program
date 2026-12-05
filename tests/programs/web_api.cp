// lib/web.cp: urls, and web.request talking to web.http_server on loopback
import "net"
import "thread"
import "web"
from "web" import request, http_server

void handler(http_server.req & q)
{
    if (str_eq(q.path, "/hello"))
    {
        let name = or_else(q.param("name"), to_str("nobody"))
        let s = f"hello {name} ({q.method})\n"
        q.reply(200, s)
        free(name)
    }
    else if (str_eq(q.path, "/echo")) q.reply(201, q.body, "application/json", "X-Len: 3\nX-Two: 2")
    else if (str_eq(q.path, "/old")) q.redirect("/hello?name=moved")
    else if (str_eq(q.path, "/see")) q.redirect("/hello", 303)
}

void server(int lfd)
{
    for (let i = 0; i < 9; i++) http_server.handle_connection(net.tcp_accept(lfd), handler)
}

// a hand written server: a chunked reply, then one ended by the close
void raw_server(int lfd)
{
    let c = net.tcp_accept(lfd)
    net.reader rd = net.reader_of(c)
    while (str_eq(rd.read_line(), "") == false) {}
    net.send_str(c, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n7;x=1\r\n, world\r\n0\r\nTrailer: t\r\n\r\n")
    close(c)
    c = net.tcp_accept(lfd)
    net.reader rd2 = net.reader_of(c)
    while (str_eq(rd2.read_line(), "") == false) {}
    net.send_str(c, "HTTP/1.0 200 OK\r\n\r\nuntil close")
    close(c)
}

int main()
{
    let u = web.parse_url("HTTP://user@Example.com:8080/a/b?x=1#frag")
    println(u.scheme, u.host, u.port, u.path)
    let v = web.parse_url("localhost")
    println(v.scheme, v.host, v.port, v.path)
    println(web.parse_url("http://:80/"), web.parse_url("http://h:99999/"))
    println(web.url_encode("a b&c/é"), web.url_decode("a+b%26c%2F%C3%A9"), web.status_text(404))
    println(web.query_value("a=1&b=two%20words&c", "b"), web.query_value("a=1&c", "c"), web.query_value("a=1", "z"))

    let lfd = net.tcp_listen(0, 16, "127.0.0.1")
    let base = f"http://127.0.0.1:{net.sock_port(lfd)}"
    let t = thread.spawn(server, lfd)
    let hello = f"{base}/hello?name=web%20user"
    let r = request.get(hello)
    println(r.status, r.reason, r.body, r.header("CONTENT-TYPE"), r.header("nope"))
    let echo = f"{base}/echo"
    let p = request.post(echo, "{\"a\": 1}", "application/json")
    println(p.status, p.body, p.size, p.header("x-two"), p.header("content-type"))
    let old = f"{base}/old"
    println(request.fetch(old))
    let see = f"{base}/see"
    let s = request.post(see, "x=1")
    println(s.status, s.body)
    let missing = f"{base}/missing"
    let m = request.get(missing)
    println(request.fetch(missing), m.status)
    let head = request.send("HEAD", hello)
    println(head.status, head.size, head.header("content-length"))
    thread.join(t)
    close(lfd)

    let l2 = net.tcp_listen(0, 16, "127.0.0.1")
    let t2 = thread.spawn(raw_server, l2)
    let base2 = f"http://127.0.0.1:{net.sock_port(l2)}/"
    let c = request.get(base2)
    println(c.status, c.body, c.size)
    println(request.fetch(base2))
    thread.join(t2)
    close(l2)
    println(request.get("https://example.com/"), request.get("http://127.0.0.1:1/", 500))
    return 0
}
