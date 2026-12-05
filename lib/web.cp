// ============================================================================
//  web.cp - http/1.1 client and server, built on net.cp       import "web"
//
//      from "web" import request, http_server
//      println(request.fetch("http://example.com/"))      // the page; an error status stops the program
//      let r = request.get("http://example.com/")         // a request.response
//      println(r.status, r.header("content-type"))        // 200 text/html
//      request.post("http://localhost:8080/api", "{\"a\": 1}", "application/json")
//
//      void hello(http_server.req & q) => q.reply(200, f"hi {q.param("name")}\n")
//      http_server.serve(8080, hello)                     // a thread per connection
//
//  web          url { scheme host port path } parse_url url_encode url_decode
//               query_value(query, name) status_text(code)
//  request      get(url, timeout_ms) post(url, body, type) send(method, url,
//               body, headers) fetch(url) -> the body (4xx / 5xx: an ERR)
//               response { status reason headers body size } header(name)
//  http_server  serve(port, handler, host) handle_connection(fd, handler)
//               req { method path query headers body size } header param
//               reply(q, status, body, type, headers) reply_bytes redirect
//
//  the client follows up to 5 redirects and reads content-length, chunked
//  and until-close bodies. the server keeps connections alive, answers 404
//  when the handler didn't reply, 400 for a bad request, 413 past 16 MiB.
//  plain http only: an https url is ERR(INVALID) (no tls).
// ============================================================================

import "net"
import "thread"

// ---- urls -------------------------------------------------------------------------

// a url's parts: "http://example.com:8080/a/b?x=1" is scheme "http", host
// "example.com", port 8080, path "/a/b?x=1" (the query stays with the path)
struct url { char * scheme; char * host; int port; char * path }

void _on_destroy(url & u) { free(u.scheme); free(u.host); free(u.path) }

// println(u): "http://example.com:80/a"
char * __str__(const url & u) => f"{u.scheme}://{u.host}:{u.port}{u.path}"

// split an address into a url. no scheme means http; no port, the scheme's
// (80, https 443); no path, "/". INVALID without a host
RESULT<url> parse_url(const char * s)
{
    url u = {0}
    let start = 0
    let sep = index_of(s, "://")
    if (sep >= 0) { u.scheme = _lower(s, sep); start = sep + 3 }
    else u.scheme = to_str("http")
    let end = start
    while (s[end] != 0 && s[end] != '/' && s[end] != '?' && s[end] != '#') end++
    let hs = start                                  // after a user@
    for (let i = start; i < end; i++) if (s[i] == '@') hs = i + 1
    let he = end
    u.port = str_eq(u.scheme, "https") ? 443 : 80
    for (let i = hs; i < end; i++)
    {
        if (s[i] != ':') continue
        he = i
        let p = 0
        for (let k = i + 1; k < end; k++)
        {
            if (s[k] < '0' || s[k] > '9' || p > 65535) return ERR(INVALID)
            p = p * 10 + ((int)s[k] - '0')
        }
        if (i + 1 == end || p > 65535) return ERR(INVALID)
        u.port = p
        break
    }
    if (he == hs) return ERR(INVALID)
    u.host = substr(s, hs, he - hs)
    let pe = end
    while (s[pe] != 0 && s[pe] != '#') pe++
    u.path = s[end] == '/' ? substr(s, end, pe - end) : f"/{substr(s, end, pe - end)}"
    return OK(u)
}

// s with every byte but A-Z a-z 0-9 - _ . ~ as %XX (a fresh string)
char * url_encode(const char * s)
{
    __sb_t b = {0}
    for (let i = 0; s[i] != 0; i++)
    {
        let c = (int)s[i] & 255
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~')
            __sb_char(b, (char)c)
        else
        {
            __sb_char(b, '%')
            __sb_char(b, "0123456789ABCDEF"[c >> 4])
            __sb_char(b, "0123456789ABCDEF"[c & 15])
        }
    }
    return __sb_finish(b)
}

// %XX back to bytes and + to a space (a fresh string)
char * url_decode(const char * s) => _decode(s, len(s))

// the decoded value of name in a query string "a=1&b=two%20words";
// NONE when it isn't there (a name without = has the value "")
OPTION<char *> query_value(const char * query, const char * name)
{
    let n = len(name)
    for (let i = 0; query[i] != 0; )
    {
        let e = i
        while (query[e] != 0 && query[e] != '&') e++
        let eq = i
        while (eq < e && query[eq] != '=') eq++
        let key = _decode(query + i, eq - i)
        let same = str_eq(key, name)
        free(key)
        if (same) return SOME(eq < e ? _decode(query + eq + 1, e - eq - 1) : to_str(""))
        i = query[e] == 0 ? e : e + 1
    }
    return NONE
}

// the words for a status code: 404 is "Not Found"
const char * status_text(int s)
{
    if (s == 100) return "Continue"
    if (s == 200) return "OK"
    if (s == 201) return "Created"
    if (s == 202) return "Accepted"
    if (s == 204) return "No Content"
    if (s == 206) return "Partial Content"
    if (s == 301) return "Moved Permanently"
    if (s == 302) return "Found"
    if (s == 303) return "See Other"
    if (s == 304) return "Not Modified"
    if (s == 307) return "Temporary Redirect"
    if (s == 308) return "Permanent Redirect"
    if (s == 400) return "Bad Request"
    if (s == 401) return "Unauthorized"
    if (s == 403) return "Forbidden"
    if (s == 404) return "Not Found"
    if (s == 405) return "Method Not Allowed"
    if (s == 408) return "Request Timeout"
    if (s == 409) return "Conflict"
    if (s == 413) return "Content Too Large"
    if (s == 429) return "Too Many Requests"
    if (s == 500) return "Internal Server Error"
    if (s == 501) return "Not Implemented"
    if (s == 502) return "Bad Gateway"
    if (s == 503) return "Service Unavailable"
    if (s == 504) return "Gateway Timeout"
    return s < 400 ? "OK" : "Error"
}

// ---- web.request: the client -------------------------------------------------

submodule request
{

    // what a server answered
    struct response
    {
        int    status      // 200
        char * reason      // "OK"
        char * headers     // "Name: value" lines, each ending in \n: use header()
        char * body        // the body, 0 terminated
        int    size        // its bytes (binary bodies may hold 0s)
    }

    void _on_destroy(response & r) { free(r.reason); free(r.headers); free(r.body) }

    // println(r): "200 OK"
    char * __str__(const response & r) => f"{r.status} {r.reason}"

    // a header's value (the name in any case), a fresh string; NONE when absent
    OPTION<char *> header(const response & r, const char * name) => _header(r.headers, name)

    // GET address: OK(the response), whatever its status
    RESULT<response> get(const char * address, int timeout_ms = 30000) => send("GET", address, null, "", timeout_ms)

    // POST body to address as content_type
    RESULT<response> post(const char * address, const char * body, const char * content_type = "application/x-www-form-urlencoded", int timeout_ms = 30000)
    {
        let h = f"Content-Type: {content_type}"
        return send("POST", address, body, h, timeout_ms)
    }

    // GET address's body, a fresh string. a 4xx / 5xx status is an error:
    // 404 / 410 NOT_FOUND, 401 / 403 DENIED, 408 / 504 TIMEOUT, else INVALID
    RESULT<char *> fetch(const char * address, int timeout_ms = 30000)
    {
        response r = get(address, timeout_ms)?
        if (r.status >= 400)
        {
            let s = r.status
            if (s == 404 || s == 410) return ERR(NOT_FOUND)
            if (s == 401 || s == 403) return ERR(DENIED)
            if (s == 408 || s == 504) return ERR(TIMEOUT)
            return ERR(INVALID)
        }
        let body = r.body
        r.body = null
        return OK(body)
    }

    // any request: method ("GET", "PUT", ...), body (null: none), extra headers
    // as "Name: value" lines separated by \n. follows up to 5 redirects
    RESULT<response> send(const char * method, const char * address, const char * body = null, const char * headers = "", int timeout_ms = 30000)
    {
        let where = to_str(address)
        let m = to_str(method)
        let b = body
        defer { free(where); free(m) }
        for (let hop = 0; ; hop++)
        {
            response r = _request_once(m, where, b, headers, timeout_ms)?
            let s = r.status
            if (hop == 5 || (s != 301 && s != 302 && s != 303 && s != 307 && s != 308)) return OK(r)
            OPTION<char *> loc = _header(r.headers, "location")
            if (!loc) return OK(r)
            char * l = loc
            let next = _join_url(where, l)
            free(l)
            free(where)
            where = next
            if (s == 303 || ((s == 301 || s == 302) && str_eq(m, "POST")))   // as browsers do: GET it
            {
                free(m)
                m = to_str("GET")
                b = null
            }
        }
        return ERR(INVALID)
    }

    RESULT<response> _request_once(const char * method, const char * address, const char * body, const char * headers, int timeout_ms)
    {
        url u = parse_url(address)?
        if (!str_eq(u.scheme, "http")) return ERR(INVALID)          // https: no tls here
        int fd = net.tcp_connect(u.host, u.port, timeout_ms)?
        defer close(fd)
        net.set_timeout(fd, timeout_ms)?
        __sb_t b = {0}
        __sb_add(b, method)
        __sb_char(b, ' ')
        __sb_add(b, u.path)
        __sb_add(b, " HTTP/1.1\r\nHost: ")
        __sb_add(b, u.host)
        if (u.port != 80) { __sb_char(b, ':'); __sb_add(b, u.port) }
        __sb_add(b, "\r\nUser-Agent: cp-web/1\r\nAccept: */*\r\nConnection: close\r\n")
        if (body != null) { __sb_add(b, "Content-Length: "); __sb_add(b, len(body)); __sb_add(b, "\r\n") }
        _add_headers(b, headers)
        __sb_add(b, "\r\n")
        if (body != null) __sb_add(b, body)
        RESULT<int> sent = net.send_all(fd, __sb_view(b), b.len)
        __sb_drop(b)
        if (!sent) return ERR(sent.error())
        net.reader rd = net.reader_of(fd)
        return _read_response(rd, str_eq(method, "HEAD"))
    }

    RESULT<response> _read_response(net.reader & rd, bool head)
    {
        response r = {0}
        for (;;)                                        // 1xx: interim, another status follows
        {
            char * line = rd.read_line(8192)?
            let sp = index_of(line, ' ')
            let ok = starts_with(line, "HTTP/") && sp > 0 && len(line) >= sp + 4
            let st = 0
            for (let i = 1; ok && i <= 3; i++)
            {
                let c = (int)line[sp + i]
                if (c < '0' || c > '9') ok = false
                st = st * 10 + c - '0'
            }
            if (!ok) { free(line); return ERR(INVALID) }
            free(r.reason)
            r.reason = to_str(line[sp + 4] == ' ' ? line + sp + 5 : "")
            r.status = st
            free(line)
            free(r.headers)
            r.headers = _read_headers(rd)?
            if (st >= 200 || st < 100) break
        }
        if (head || r.status == 204 || r.status == 304) r.body = to_str("")
        else
        {
            RESULT<int> n = _read_body(rd, r.headers, -1, r.body)
            if (!n) return ERR(n.error())
            r.size = n
        }
        return OK(r)
    }
}

// ---- web.http_server ------------------------------------------------------------

submodule http_server
{

    // a request the server got; answer it with reply(...)
    struct req
    {
        char * method      // "GET"
        char * path        // "/users/7" (still %-encoded: url_decode it)
        char * query       // "a=1&b=2", "" without one: param()
        char * headers     // "Name: value" lines, each ending in \n: header()
        char * body        // 0 terminated
        int    size        // body bytes
        int    fd          // the connection
        bool   replied
        bool   keep_alive  // after the reply, wait for another request on fd
    }

    void _on_destroy(req & q) { free(q.method); free(q.path); free(q.query); free(q.headers); free(q.body) }

    // a request header's value (the name in any case), a fresh string; NONE when absent
    OPTION<char *> header(const req & q, const char * name) => _header(q.headers, name)

    // a query parameter, decoded (a fresh string); NONE when absent.
    // a form post's fields: web.query_value(q.body, name)
    OPTION<char *> param(const req & q, const char * name) => query_value(q.query, name)

    // answer with status and body (once per request). headers: extra
    // "Name: value" lines separated by \n
    RESULT<int> reply(req & q, int status, const char * body, const char * content_type = "text/plain; charset=utf-8", const char * headers = "")
        => reply_bytes(q, status, body, len(body), content_type, headers)

    // the same with n bytes of data (binary bodies)
    RESULT<int> reply_bytes(req & q, int status, const char * data, int n, const char * content_type = "application/octet-stream", const char * headers = "")
    {
        if (q.replied) return ERR(INVALID)
        q.replied = true
        __sb_t b = {0}
        __sb_add(b, "HTTP/1.1 ")
        __sb_add(b, status)
        __sb_char(b, ' ')
        __sb_add(b, status_text(status))
        __sb_add(b, "\r\nContent-Type: ")
        __sb_add(b, content_type)
        __sb_add(b, "\r\nContent-Length: ")
        __sb_add(b, n)
        __sb_add(b, q.keep_alive ? "\r\n" : "\r\nConnection: close\r\n")
        _add_headers(b, headers)
        __sb_add(b, "\r\n")
        if (!str_eq(q.method, "HEAD")) __sb_put(b, data, n)
        RESULT<int> r = net.send_all(q.fd, __sb_view(b), b.len)
        __sb_drop(b)
        if (!r) { q.keep_alive = false; return ERR(r.error()) }
        return OK(n)
    }

    // answer "go to location" (302 Found; 301 for good, 303 to GET it, 307 / 308 keep the method)
    RESULT<int> redirect(req & q, const char * location, int status = 302)
    {
        let h = f"Location: {location}"
        return reply(q, status, "", "text/plain", h)
    }

    // listen on port and answer every request with handler, each connection on
    // a thread of its own. returns only when it can't listen (port taken, say)
    RESULT<int> serve(int port, fn(req &) -> void handler, const char * host = "0.0.0.0")
    {
        int lfd = net.tcp_listen(port, 128, host)?
        for (;;)
        {
            RESULT<int> c = net.tcp_accept(lfd)
            if (!c) { sleep_ms(10); continue }          // out of fds, say: let some close
            let job = (_job *)alloc(sizeof(_job))
            job->fd = c
            job->handler = handler
            let t = thread.spawn(_job_main, (int)job)
            if (t.tid < 0) { close(job->fd); free((char *)job); continue }
            thread.detach(t)
        }
        return OK(0)
    }

    // serve the requests of one accepted connection, then close it: for your
    // own accept loop (a thread pool, one at a time, a test)
    void handle_connection(int fd, fn(req &) -> void handler, int max_body = 16 << 20)
    {
        net.set_timeout(fd, 30000).or_else(0)           // an idle client is dropped
        net.reader rd = net.reader_of(fd)
        for (;;)
        {
            RESULT<req> r = _read_request(rd, fd, max_body)
            if (!r)
            {
                let e = r.error()
                if (e == INVALID) _raw_reply(fd, "400 Bad Request")
                else if (e == NO_MEMORY) _raw_reply(fd, "413 Content Too Large")
                break
            }
            req q = r
            handler(q)
            if (!q.replied) reply(q, 404, "not found\n").or_else(0)
            if (!q.keep_alive) break
        }
        close(fd)
    }

    struct _job { int fd; fn(req &) -> void handler }

    void _job_main(int p)
    {
        let j = (_job *)p
        let fd = j->fd
        let h = j->handler
        free((char *)j)
        handle_connection(fd, h)
    }

    void _raw_reply(int fd, const char * status)
    {
        let s = f"HTTP/1.1 {status}\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"
        net.send_str(fd, s).or_else(0)
    }

    // the next request on a connection. CLOSED when the client is done, INVALID
    // for something that isn't http, NO_MEMORY for a body over max_body
    RESULT<req> _read_request(net.reader & rd, int fd, int max_body)
    {
        req q = {0}
        q.fd = fd
        char * line = rd.read_line(8192)?
        while (line[0] == 0) { free(line); line = rd.read_line(8192)? }   // stray blank lines
        let a = index_of(line, ' ')
        let b = a < 0 ? -1 : index_of(line, " ", a + 1)
        if (a <= 0 || b < 0) { free(line); return ERR(INVALID) }
        q.method = substr(line, 0, a)
        let t = a + 1
        let qm = t
        while (qm < b && line[qm] != '?') qm++
        q.path = substr(line, t, qm - t)
        q.query = qm < b ? substr(line, qm + 1, b - qm - 1) : to_str("")
        let http11 = str_eq(line + b + 1, "HTTP/1.1")
        let ok = starts_with(line + b + 1, "HTTP/1.")
        free(line)
        if (!ok) return ERR(INVALID)
        q.headers = _read_headers(rd)?
        OPTION<char *> conn = _header(q.headers, "connection")
        char * c = or_else(conn, (char *)null)
        q.keep_alive = c == null ? http11 : (http11 ? !_ieq(c, "close", 6) : _ieq(c, "keep-alive", 11))
        free(c)
        OPTION<char *> expect = _header(q.headers, "expect")       // curl's "100-continue": say go on
        char * x = or_else(expect, (char *)null)
        if (x != null) { if (_ieq(x, "100-continue", 13)) net.send_str(fd, "HTTP/1.1 100 Continue\r\n\r\n").or_else(0); free(x) }
        q.size = _read_body(rd, q.headers, max_body, q.body)?
        return OK(q)
    }
}

// ---- shared parsing -----------------------------------------------------------------

// header lines up to the blank one, as "Name: value\n" lines
RESULT<char *> _read_headers(net.reader & rd)
{
    __sb_t b = {0}
    for (;;)
    {
        RESULT<char *> l = rd.read_line(65536)
        if (!l) { __sb_drop(b); return ERR(l.error() == CLOSED ? INVALID : l.error()) }
        char * line = l
        let blank = line[0] == 0
        if (!blank) { __sb_add(b, line); __sb_char(b, '\n') }
        free(line)
        if (blank) break
        if (b.len > 1 << 20) { __sb_drop(b); return ERR(INVALID) }
    }
    return OK(__sb_finish(b))
}

// the body the headers announce into out (a fresh block): chunked,
// content-length, or (max < 0, a response) until the peer closes.
// OK(its size); NO_MEMORY when it is over max (max >= 0)
RESULT<int> _read_body(net.reader & rd, const char * headers, int max, char * & out)
{
    OPTION<char *> te = _header(headers, "transfer-encoding")
    char * enc = or_else(te, (char *)null)
    let chunked = enc != null && contains(enc, "chunked")
    free(enc)
    if (chunked) return _read_chunked(rd, max, out)
    OPTION<char *> cl = _header(headers, "content-length")
    char * lens = or_else(cl, (char *)null)
    if (lens == null && max >= 0) { out = to_str(""); return OK(0) }   // a request without a body
    if (lens == null)
    {
        char * all = rd.read_all()?
        out = all
        return OK(len(all))
    }
    RESULT<int> parsed = parse_int(lens)
    free(lens)
    if (!parsed) return ERR(INVALID)
    int n = parsed
    if (n < 0) return ERR(INVALID)
    if (max >= 0 && n > max) return ERR(NO_MEMORY)
    let buf = alloc(n + 1)
    RESULT<int> got = rd.read_exact(buf, n)
    if (!got) { free(buf); return ERR(got.error()) }
    buf[n] = 0
    out = buf
    return OK(n)
}

// a chunked body: hex size lines, each followed by that many bytes
RESULT<int> _read_chunked(net.reader & rd, int max, char * & out)
{
    __sb_t b = {0}
    for (;;)
    {
        RESULT<char *> l = rd.read_line(8192)
        if (!l) { __sb_drop(b); return ERR(INVALID) }
        char * line = l
        let size = 0, digits = 0
        for (let i = 0; line[i] != 0 && line[i] != ';' && size < (1 << 40); i++)
        {
            let c = (int)line[i]
            let d = c >= '0' && c <= '9' ? c - '0' : (c >= 'a' && c <= 'f' ? c - 'a' + 10 : (c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1))
            if (d < 0) { if (c == ' ' || c == '\t') continue; digits = -1; break }
            size = size * 16 + d
            digits++
        }
        free(line)
        if (digits <= 0) { __sb_drop(b); return ERR(INVALID) }
        if (size == 0) break
        if (max >= 0 && b.len + size > max) { __sb_drop(b); return ERR(NO_MEMORY) }
        let chunk = alloc(size)
        RESULT<int> got = rd.read_exact(chunk, size)
        if (got) __sb_put(b, chunk, size)
        free(chunk)
        RESULT<char *> crlf = rd.read_line(8)
        if (!got || !crlf) { __sb_drop(b); return ERR(INVALID) }
        char * end = crlf
        free(end)
    }
    for (;;)                                        // trailer headers, up to a blank line
    {
        RESULT<char *> l = rd.read_line(65536)
        if (!l) break
        char * line = l
        let blank = line[0] == 0
        free(line)
        if (blank) break
    }
    let n = b.len
    out = __sb_finish(b)
    return OK(n)
}

// "Name: value" lines into b, each ending in \r\n
void _add_headers(__sb_t & b, const char * h)
{
    for (let i = 0; h[i] != 0; )
    {
        let e = i
        while (h[e] != 0 && h[e] != '\n') e++
        let n = e - i
        if (n > 0 && h[e - 1] == '\r') n--
        if (n > 0) { __sb_put(b, h + i, n); __sb_add(b, "\r\n") }
        i = h[e] == 0 ? e : e + 1
    }
}

// name's value among "Name: value\n" lines, trimmed (a fresh string)
OPTION<char *> _header(const char * h, const char * name)
{
    let n = len(name)
    for (let i = 0; h != null && h[i] != 0; )
    {
        let e = i
        while (h[e] != 0 && h[e] != '\n') e++
        if (e - i > n && h[i + n] == ':' && _ieq(h + i, name, n))
        {
            let v = i + n + 1
            while (v < e && (h[v] == ' ' || h[v] == '\t')) v++
            let ve = e
            while (ve > v && (h[ve - 1] == ' ' || h[ve - 1] == '\t' || h[ve - 1] == '\r')) ve--
            return SOME(substr(h, v, ve - v))
        }
        i = h[e] == 0 ? e : e + 1
    }
    return NONE
}

// the first n bytes of a and b equal, ignoring case (n may count b's 0: exact)
bool _ieq(const char * a, const char * b, int n)
{
    for (let i = 0; i < n; i++)
    {
        let x = (int)a[i], y = (int)b[i]
        if (x >= 'A' && x <= 'Z') x += 32
        if (y >= 'A' && y <= 'Z') y += 32
        if (x != y) return false
        if (x == 0) return true
    }
    return true
}

char * _lower(const char * s, int n)
{
    let out = substr(s, 0, n)
    for (let i = 0; i < n; i++) if (out[i] >= 'A' && out[i] <= 'Z') out[i] = out[i] + 32
    return out
}

int _hexval(int c) => c >= '0' && c <= '9' ? c - '0' : (c >= 'a' && c <= 'f' ? c - 'a' + 10 : (c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1))

char * _decode(const char * s, int n)
{
    __sb_t b = {0}
    for (let i = 0; i < n; i++)
    {
        let c = s[i]
        if (c == '+') { __sb_char(b, ' '); continue }
        if (c == '%' && i + 2 < n + 0 + 1 && _hexval(s[i + 1]) >= 0 && _hexval(s[i + 2]) >= 0)
        {
            __sb_char(b, (char)(_hexval(s[i + 1]) * 16 + _hexval(s[i + 2])))
            i += 2
            continue
        }
        __sb_char(b, c)
    }
    return __sb_finish(b)
}

// where a redirect's location points, from base: absolute, //host, /path, or relative
char * _join_url(const char * base, const char * loc)
{
    if (contains(loc, "://")) return to_str(loc)
    RESULT<url> pu = parse_url(base)
    if (!pu) return to_str(loc)
    url u = pu
    if (starts_with(loc, "//")) return f"{u.scheme}:{loc}"
    if (starts_with(loc, "/")) return f"{u.scheme}://{u.host}:{u.port}{loc}"
    let q = index_of(u.path, '?')                   // relative: next to the base's last /
    let end = q < 0 ? len(u.path) : q
    while (end > 0 && u.path[end - 1] != '/') end--
    u.path[end] = 0                                 // u is ours: cut its path to the directory
    return f"{u.scheme}://{u.host}:{u.port}{u.path}{loc}"
}
