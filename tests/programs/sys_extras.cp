// the systems additions: thread_local, thread channels / atomics / semaphores /
// rwlock, process environment and working directories, files temp files /
// locks / links, unix sockets, fifos
import "thread"
import "process"
import "files"
import "net"
import "pipe"
import "ds"

thread.channel<int> jobs = {}
thread.atomic total = {0}
thread.semaphore slots = {2}
char * sock_path
thread_local int t_hits
thread_local char t_name[8]
thread.rwlock rw = {}
int rw_a, rw_b
thread.atomic rw_bad = {0}

void tls_worker(int id)
{
    for (let i = 0; i < 1000; i++) t_hits++
    t_name[0] = (char)('a' + id)
    total.add(t_hits)
}

void rw_reader(int id)
{
    for (let i = 0; i < 5000; i++) { rw.read_lock(); if (rw_a != rw_b) rw_bad.add(1); rw.read_unlock() }
}

void rw_writer(int id)
{
    for (let i = 0; i < 2000; i++) { rw.write_lock(); rw_a++; rw_b++; rw.write_unlock() }
}

void worker(int id)
{
    for (let j in jobs) { slots.acquire(); total.add(j); slots.release() }
}

void client(int x)
{
    let c = net.unix_connect(sock_path)
    net.send_str(c, "hello unix\n")
    close(c)
}

int main()
{
    // threads
    let a = thread.spawn(worker, 1)
    let b = thread.spawn(worker, 2)
    for (let i = 1; i <= 100; i++) jobs.send(i)
    jobs.close()
    a.join(); b.join()
    println(total.load(), jobs.send(5), len(jobs), jobs.try_recv(), thread.cpu_count() > 0)
    thread.mutex m = {}
    thread.condition c = {}
    m.lock()
    println(c.wait_ms(m, 10))
    m.unlock()
    println(total.compare_swap(5050, 1), total.exchange(7), total.sub(2), slots.try_acquire())

    // thread_local: every thread has its own, starting at zero
    total.store(0)
    t_hits = 42
    thread.thread tt[3]
    for (let i in 0..3) tt[i] = thread.spawn(tls_worker, i)
    for (let& x in tt) x.join()
    println(total.load(), t_hits, t_name[0] == 0)

    // rwlock: readers never see a half done write
    thread.thread rt[5]
    for (let i in 0..3) rt[i] = thread.spawn(rw_reader, i)
    for (let i in 3..5) rt[i] = thread.spawn(rw_writer, i)
    for (let& x in rt) x.join()
    println(rw_a, rw_b, rw_bad.load(), rw.try_write_lock(), rw.try_read_lock())
    rw.write_unlock()

    // process
    OPTION<char *> none = process.env("CP_SYS_EXTRAS_UNSET")
    println(none)
    process.set_env("CP_SYS", "one")
    process.set_env("CP_SYS", "two")
    println(process.env("CP_SYS"), process.output("sh", "-c", "echo child $CP_SYS"))
    process.unset_env("CP_SYS")
    println(process.output("sh", "-c", "echo [$CP_SYS]"), process.set_env("A=B", "x"))
    println(process.run("sh", "-c", "exit 3"), files.exists(process.exe_path()))
    println(process.output_in("/usr", "pwd"), process.run_in("/", "sh", "-c", "test $(pwd) = /"))
    println(process.run_in("/nonexistent-dir", "true"))

    // files
    let t = files.temp_file("cp")
    files.write(t, "one\r\ntwo\n\nlast")
    let lines = files.read_lines(t)
    println(lines, lines.count)
    ds.free_all(lines)
    int fd = files.open(t, "a")
    int fd2 = files.open(t, "r")
    files.lock(fd)
    println(files.lock(fd2, true, false))
    files.unlock(fd)
    println(files.lock(fd2, false, false), files.sync(fd))
    close(fd); close(fd2)
    files.path.set_modified(t, 1000000000)
    let md = files.path.metadata(t)
    println(md.modified)
    int out = files.open(t, "w")
    process.options po = {.dir = "/usr", .stdout_fd = out}
    process.wait(process.spawn_with(po, "pwd"))
    close(out)
    println(files.read(t))
    let hard = f"{t}.hard", soft = f"{t}.soft"
    files.path.link(t, hard)
    files.path.symlink(t, soft)
    println(files.size(hard), str_eq(files.path.read_link(soft), t))
    files.delete(hard); files.delete(soft)

    // unix sockets, udp_connect, fifos
    sock_path = to_str(f"{t}.sock")
    let srv = net.unix_listen(sock_path)
    let th = thread.spawn(client, 0)
    let s = net.tcp_accept(srv)
    println(net.recv_line(s))
    th.join(); close(s); close(srv); files.delete(sock_path)
    let u = net.udp_bind(0, "127.0.0.1")
    let uc = net.udp_connect("127.0.0.1", net.sock_port(u))
    net.send_str(uc, "dgram")
    println(net.recv_str(u), len(net.hostname()) > 0)
    close(u); close(uc)
    let fifo = f"{t}.fifo"
    pipe.make_fifo(fifo)
    let fm = files.path.metadata(fifo)
    println(fm.is_file, fm.is_directory)
    files.delete(fifo); files.delete(t)
    return 0
}
