// ============================================================================
//  signal.cp - signals: Ctrl-C, SIGTERM, ...                  import "signal"
//
//      signal.catch(signal.TERM)                // count it quietly: no handler code
//      while (!signal.caught(signal.TERM)) work()
//
//      void on_int(int sig) { write("bye\n"); exit(130) }
//      signal.register(signal.INT, on_int)      // or run a function the moment it comes
//
//  SIGNALS
//      HUP INT QUIT KILL USR1 USR2 PIPE ALRM TERM CHLD CONT STOP WINCH
//
//  THE SAFE WAY: COUNT THEM
//      catch(sig)                    count sig instead of acting on it
//      caught(sig) -> int            how many came since the last look (resets to 0)
//      wait(sig) -> RESULT<int>      block until it comes: OK(how many times)
//
//  HANDLERS AND ACTIONS
//      register(sig, handler)        run handler(sig) the moment it comes
//      ignore(sig)                   drop it (ignore(PIPE): a dead reader is ERR(CLOSED))
//      restore(sig)                  back to the default action (most end the program)
//
//  SENDING
//      raise(sig)                    to this program (output is flushed first)
//      send(pid, sig)                to another process; sig 0 only checks it exists
//      name(sig) -> char *           "SIGINT", ... (a fresh string)
//
//  NOTES
//      a handler interrupts the program wherever it is, like C's signal(): it
//      should only set a flag, write() or exit(), never allocate or print.
//      catch / caught / wait have no such limits. linux: rt_sigaction with
//      SA_RESTART; SEGV, FPE, BUS stay std's (the crash trace). windows has no
//      signals: Ctrl-C is INT, Ctrl-Break QUIT, closing the console TERM, each
//      on a thread of its own; send ends the other process.
// ============================================================================

define HUP   1     // the terminal went away
define INT   2     // Ctrl-C
define QUIT  3     // Ctrl-\ (windows: Ctrl-Break)
define KILL  9     // can't be caught, ignored or restored
define USR1  10   // user signal 1: yours to define
define USR2  12   // user signal 2: yours to define
define PIPE  13    // writing to a pipe / socket nobody reads
define ALRM  14   // a timer (alarm) went off
define TERM  15    // "please stop": kill's default, process.terminate
define CHLD  17    // a child ended (ignored by default)
define CONT  18   // continue after a STOP
define STOP  19    // can't be caught either
define WINCH 28    // the terminal was resized (ignored by default)

int _count[65]     // catch's tallies, taken by caught
int _how[65]       // windows: 0 default, 1 ignored, 2 a handler, 3 caught
int _handler[65]   // windows: the handler's address
bool _console      // windows: our console handler is installed

// handler 0: the default action, 1: ignore, else a C function's address
RESULT<int> _set(int sig, int how, int handler)
{
    if (sig < 1 || sig > 64 || sig == 7 || sig == 8 || sig == 11) return ERR(INVALID) // crash signals are std's
    if (__windows())
    {
        if (sig == KILL || sig == STOP) return ERR(INVALID)
        if (!_console)
        {
            __threaded = true                       // the handler runs on a thread of its own
            extern fn(int32) -> int32 entry = _on_console
            if (__u32(__wincall("SetConsoleCtrlHandler", (int)entry, 1)) == 0) return ERR(os_error(__win_last_error()))
            _console = true
        }
        _handler[sig] = handler
        _how[sig] = how
        return OK(0)
    }
    int sa[4]                                       // struct sigaction { handler, flags, restorer, mask }
    sa[0] = handler
    sa[1] = 0x14000000                              // SA_RESTORER | SA_RESTART
    sa[2] = __sigreturn_entry()
    sa[3] = 0
    return os_result(syscall(13, sig, sa, 0, 8))    // rt_sigaction
}

// register(signal.INT, on_int): run on_int(sig) whenever sig comes. any
// named function (or a lambda that captures nothing) taking an int
RESULT<int> register(int sig, extern fn(int32) -> void handler) => _set(sig, 2, (int)handler)

// let sig come and go unnoticed (ignore(PIPE): a write to a closed pipe is
// then an ERR(CLOSED) instead of the end of the program)
RESULT<int> ignore(int sig) => _set(sig, 1, 1)

// back to the default action: most signals end the program
RESULT<int> restore(int sig) => _set(sig, 0, 0)

// count sig instead of acting on it: caught / wait read the count
RESULT<int> catch(int sig)
{
    extern fn(int32) -> void tally = _tally
    return _set(sig, 3, (int)tally)
}
void _tally(int sig) { __atomic_add(&_count[sig], 1) }

// how many times sig came since the last look (0: not since). needs catch
int caught(int sig) => sig >= 1 && sig <= 64 ? __atomic_xchg(&_count[sig], 0) : 0

// block until sig comes (catching it from now on if nothing was): OK(how
// many times it came)
RESULT<int> wait(int sig)
{
    if (sig < 1 || sig > 64) return ERR(INVALID)
    if (__windows() ? _how[sig] != 3 : !_catching(sig)) catch(sig)?
    for (;;)
    {
        let n = caught(sig)
        if (n > 0) return OK(n)
        sleep_ms(10)                                // linux: a signal cuts the sleep short
    }
    return OK(0)
}

// linux: is _tally sig's handler now?
bool _catching(int sig)
{
    int old[4] = {0}
    syscall(13, sig, 0, old, 8)                     // rt_sigaction(sig, null, &old)
    extern fn(int32) -> void tally = _tally
    return old[0] == (int)tally
}

// send sig to this program (this thread on linux). output so far is flushed
// first, in case it ends the program
RESULT<int> raise(int sig)
{
    if (sig < 1 || sig > 64) return ERR(INVALID)
    __out_sync()
    if (__windows())
    {
        if (!_dispatch(sig) && !_ignored_by_default(sig)) exit(128 + sig)
        return OK(0)
    }
    return os_result(syscall(234, syscall(39), syscall(186), sig))  // tgkill(getpid, gettid)
}

// send sig to another process (kill(2)). windows: it ends (exit code
// 128 + sig), as an unhandled signal would on linux; sig 0 only checks that
// it exists
RESULT<int> send(int pid, int sig)
{
    if (sig < 0 || sig > 64) return ERR(INVALID)
    if (!__windows()) return os_result(syscall(62, pid, sig))
    if (pid == __u32(__wincall("GetCurrentProcessId"))) return sig == 0 ? OK(0) : raise(sig)
    let h = __wincall("OpenProcess", sig == 0 ? 0x1000 : 1, 0, pid)    // QUERY_LIMITED_INFORMATION / TERMINATE
    if (h == 0) return ERR(os_error(__win_last_error()))
    let ok = sig == 0 || __u32(__wincall("TerminateProcess", h, 128 + sig)) != 0
    let err = ok ? 0 : __win_last_error()
    __wincall("CloseHandle", h)
    return os_result(err)
}

// "SIGINT", "SIGTERM", ...; "SIG<n>" for one without a name here (a fresh string)
char * name(int sig)
{
    const char * names[29] = { "", "SIGHUP", "SIGINT", "SIGQUIT", "SIGILL", "SIGTRAP", "SIGABRT", "SIGBUS",
        "SIGFPE", "SIGKILL", "SIGUSR1", "SIGSEGV", "SIGUSR2", "SIGPIPE", "SIGALRM", "SIGTERM", "SIGSTKFLT",
        "SIGCHLD", "SIGCONT", "SIGSTOP", "SIGTSTP", "SIGTTIN", "SIGTTOU", "SIGURG", "SIGXCPU", "SIGXFSZ",
        "SIGVTALRM", "SIGPROF", "SIGWINCH" }
    if (sig >= 1 && sig <= 28) return to_str(names[sig])
    return f"SIG{sig}"
}

// ---- windows ----------------------------------------------------------------

bool _ignored_by_default(int sig) => sig == CHLD || sig == CONT || sig == 23 || sig == WINCH

// run what sig is set to; false: it has the default action
bool _dispatch(int sig)
{
    let how = _how[sig]
    if (how == 0) return false
    if (how == 2 || how == 3) ((extern fn(int32) -> void)_handler[sig])((int32)sig)
    return true
}

// SetConsoleCtrlHandler's callback, on a thread of its own: TRUE when we
// handled the event, FALSE for windows' default (ending the program)
int32 _on_console(int32 kind)
{
    let sig = kind == 0 ? INT : kind == 1 ? QUIT : TERM // Ctrl-C, Ctrl-Break, close / logoff / shutdown
    return _dispatch(sig) ? (int32)1 : (int32)0
}
