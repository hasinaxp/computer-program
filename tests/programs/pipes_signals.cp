// pipe.cp, process.spawn_io / output, and signal.cp
import "pipe"
import "process"
import "signal"

int hits
void on_usr1(int sig) { hits += sig }

int main()
{
    // a pipe within one program
    let p = pipe.create()
    p.write("one\r\ntwo\nthree")
    p.close_write()
    println(p.read_line(), p.read_line(), p.read_all(), p.read_line())   // one two three none
    p.close()

    // a child's output, and feeding a child's input
    println(process.output("echo", "from", "echo"))            // from echo
    let in = pipe.create()
    let out = pipe.create()
    let pid = process.spawn_io(in.read_fd, out.write_fd, -1, "tr", "a-z", "A-Z")
    in.close_read()
    out.close_write()
    in.write("shout\n")
    in.close_write()
    println(out.read_all(), process.wait(pid))                  // SHOUT 0
    out.close()
    println(process.output("/no/such/program"))                 // error: not found

    // a closed reader: ERR(CLOSED) once SIGPIPE is ignored
    signal.ignore(signal.PIPE)
    let q = pipe.create()
    q.close_read()
    println(q.write("x"))                                       // error: closed
    q.close()

    // signals
    signal.register(signal.USR1, on_usr1)
    signal.raise(signal.USR1)
    signal.raise(signal.USR1)
    println(hits)                                               // 20
    signal.catch(signal.USR2)
    println(signal.caught(signal.USR2))                         // 0
    signal.raise(signal.USR2)
    signal.raise(signal.USR2)
    println(signal.caught(signal.USR2), signal.caught(signal.USR2)) // 2 0
    let child = process.spawn("sh", "-c", f"sleep 0.1; kill -TERM {process.id()}").or_else(-1)
    println(signal.wait(signal.TERM))                           // 1
    process.wait(child)
    signal.ignore(signal.TERM)
    signal.raise(signal.TERM)                                 // nothing happens
    println(signal.name(signal.INT), signal.name(40), signal.register(11, on_usr1))
    signal.restore(signal.USR1)
    let me = process.spawn("sleep", "5").or_else(-1)
    println(signal.send(me, signal.KILL), process.wait(me))     // 0 137
    return 0
}
