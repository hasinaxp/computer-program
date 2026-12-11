// ============================================================================
//  regex.cp - regular expressions                             import "regex"
//
//      let re = regex.compile("(\\w+)@(\\w+)\\.com")
//      let m = re.search("mail bob@example.com today")
//      if (m) println(m.group(1), m.start(), m.end())      // bob 5 20
//      for (let x in re.matches(text)) println(x)
//      println(regex.replace("\\d+", "a1b22", "#"))         // a#b#
//
//  PATTERNS
//      compile(src) -> pattern        a bad pattern stops the program
//      is_valid(src) -> bool          check first
//
//  MATCHING                           p: a pattern
//      p.search(s, from = 0) -> found the first match; if (m) / println(m)
//      p.test(s) -> bool              a match anywhere
//      p.full(s) -> bool              the whole string matches
//      p.matches(s)                   for-in over the non overlapping matches
//      p.count(s) -> int
//      p.find_all(s) -> vector<char *>   the matched texts (ds.free_all)
//      p.split(s) -> vector<char *>      the text between matches (ds.free_all)
//      p.replace(s, with) -> char *      every match replaced
//      test(src, s) replace(src, s, with)   the same with the pattern as a string
//
//  A MATCH                            m: found (g: a group, 0 = the whole match)
//      m.group(g) -> char *           its text (fresh)
//      m.start(g) m.end(g) -> int     its offsets in s
//
//  SYNTAX (python's re, the common part)
//      .  [abc]  [^a-z]  \d \w \s \D \W \S  \b \B  ^  $
//      ( )  (?: )  a|b  * + ? {n} {n,} {,m} {n,m}  and lazy *? +? ?? {n,m}?
//      (?i) at the very start: ignore case.   \n \t \r \. \\ ... escapes
//
//  NOTES
//      no backreferences; ^ and $ are the ends of the whole string. matching
//      backtracks with a visited set: time at most pattern * text, never
//      exponential. a pattern frees itself at scope exit.
// ============================================================================
import "ds"

enum _op_t { _CHAR, _ANY, _SET, _BOL, _EOL, _WORD, _NWORD, _SPLIT, _JMP, _SAVE, _MATCH }
struct _inst { int op; int x; int y }      // x: char / set / slot / jump; y: split's 2nd jump
struct _set { char bits[32] }

// a compiled regex: compile() once, match many times. frees itself.
struct pattern { ds.vector<_inst> prog; ds.vector<_set> sets; int groups }

// one match: if (m), m.group(i), m.start(i), m.end(i), println(m)
struct found
{
    const char * text  // the string searched (borrowed)
    int count          // groups + 1 when it matched, 0 when it didn't
    int spans[64]      // start, end of group i at 2i, 2i + 1 (-1: didn't take part)
}

// ---- compiling ------------------------------------------------------------------

struct _parser { const char * s; int i; int n; pattern * p; bool icase; char * err }

int _emit(_parser & ps, int op, int x = 0, int y = 0) { ps.p->prog.push(_inst{op, x, y}); return ps.p->prog.count - 1 }
void _fail(_parser & ps, const char * msg) { if (!ps.err) ps.err = concat(msg, f" at {ps.i} in '{ps.s}'") }
bool _at(_parser & ps, char c) => ps.i < ps.n && ps.s[ps.i] == c

void _add(_set & st, int c) { st.bits[c >> 3] |= (char)(1 << (c & 7)) }
bool _in(_set & st, int c) => (((int)st.bits[c >> 3] >> (c & 7)) & 1) != 0
bool _alpha(int c) => (c | 32) >= 'a' && (c | 32) <= 'z'

void _add_char(_parser & ps, _set & st, int c)
{
    _add(st, c)
    if (ps.icase && _alpha(c)) _add(st, c ^ 32)
}

void _emit_set(_parser & ps, _set & st, bool negate)
{
    if (negate) for (let k in 0..32) st.bits[k] = (char)~st.bits[k]
    ps.p->sets.push(st)
    _emit(ps, _SET, ps.p->sets.count - 1)
}

void _char(_parser & ps, int c)
{
    if (!ps.icase || !_alpha(c)) { _emit(ps, _CHAR, c); return }
    _set st = {}
    _add_char(ps, st, c)
    _emit_set(ps, st, false)
}

int _escape_char(int e)
{
    if (e == 'n') return '\n'
    if (e == 't') return '\t'
    if (e == 'r') return '\r'
    if (e == 'f') return 12
    if (e == 'v') return 11
    if (e == '0') return 0
    return e
}

// \d \w \s (\D \W \S: everything else): added to st. false when e is none of them
bool _class_escape(_set & st, int e)
{
    _set k = {}
    int lo = e | 32
    if (lo == 'd') for (let c in '0'..'9' + 1) _add(k, c)
    else if (lo == 'w')
    {
        for (let c in 0..128) if (_alpha(c) || (c >= '0' && c <= '9') || c == '_') _add(k, c)
    }
    else if (lo == 's')
    {
        for (let c in 9..14) _add(k, c)
        _add(k, ' ')
    }
    else return false
    for (let i in 0..32) st.bits[i] |= e == lo ? k.bits[i] : (char)~k.bits[i]
    return true
}

void _class(_parser & ps)   // after the '['
{
    _set st = {}
    bool negate = _at(ps, '^')
    if (negate) ps.i++
    for (bool first = true; ; first = false)
    {
        if (ps.i >= ps.n) { _fail(ps, "missing ]"); return }
        int c = ps.s[ps.i++]
        if (c == ']' && !first) break
        if (c == '\\' && ps.i < ps.n)
        {
            int e = ps.s[ps.i++]
            if (_class_escape(st, e)) continue
            c = _escape_char(e)
        }
        int hi = c
        if (_at(ps, '-') && ps.i + 1 < ps.n && ps.s[ps.i + 1] != ']')
        {
            ps.i++
            hi = ps.s[ps.i++]
            if (hi == '\\' && ps.i < ps.n) hi = _escape_char(ps.s[ps.i++])
            if (hi < c) { _fail(ps, "bad range"); return }
        }
        for (let k in c..hi + 1) _add_char(ps, st, k)
    }
    _emit_set(ps, st, negate)
}

void _atom(_parser & ps)
{
    int c = ps.s[ps.i++]
    if (c == '(')
    {
        int g = -1
        if (_at(ps, '?') && ps.i + 1 < ps.n && ps.s[ps.i + 1] == ':') ps.i += 2
        else
        {
            g = ++ps.p->groups
            if (g > 31) _fail(ps, "more than 31 groups")
            _emit(ps, _SAVE, 2 * g)
        }
        _alt(ps)
        if (!_at(ps, ')')) { _fail(ps, "missing )"); return }
        ps.i++
        if (g >= 0) _emit(ps, _SAVE, 2 * g + 1)
    }
    else if (c == '[') _class(ps)
    else if (c == '.') _emit(ps, _ANY)
    else if (c == '^') _emit(ps, _BOL)
    else if (c == '$') _emit(ps, _EOL)
    else if (c == '*' || c == '+' || c == '?') { ps.i--; _fail(ps, "nothing to repeat") }
    else if (c == '\\')
    {
        if (ps.i >= ps.n) { _fail(ps, "a pattern can't end in \\"); return }
        int e = ps.s[ps.i++]
        _set st = {}
        if (e == 'b') _emit(ps, _WORD)
        else if (e == 'B') _emit(ps, _NWORD)
        else if (_class_escape(st, e)) _emit_set(ps, st, false)
        else _char(ps, _escape_char(e))
    }
    else _char(ps, c)
}

int _number(_parser & ps)   // digits at ps.i, -1 when there are none
{
    int v = -1
    while (ps.i < ps.n && ps.s[ps.i] >= '0' && ps.s[ps.i] <= '9' && v < 100000)
        v = (v < 0 ? 0 : v * 10) + (ps.s[ps.i++] - '0')
    return v
}

// {n} {n,} {n,m} at ps.i: false (nothing read) when it isn't one: then '{' is a plain character
bool _counts(_parser & ps, int & lo, int & hi)
{
    int at = ps.i
    ps.i++
    lo = _number(ps)
    hi = lo
    bool comma = _at(ps, ',')
    if (comma) { ps.i++; hi = _number(ps) }
    if (lo < 0 && comma && hi >= 0) lo = 0   // {,n}: python's {0,n}
    if (lo < 0 || !_at(ps, '}')) { ps.i = at; return false }
    ps.i++
    return true
}

void _split(_parser & ps, int a, int b, bool lazy) { _emit(ps, _SPLIT, lazy ? b : a, lazy ? a : b) }

// the atom at prog[from..] repeated lo to hi times (hi -1: no limit)
void _repeat(_parser & ps, int from)
{
    if (ps.i >= ps.n || ps.err) return
    int c = ps.s[ps.i]
    int lo = 0, hi = -1
    if (c == '{') { if (!_counts(ps, lo, hi)) return }
    else if (c == '*' || c == '+' || c == '?')
    {
        ps.i++
        if (c == '+') lo = 1
        if (c == '?') hi = 1
    }
    else return
    bool lazy = _at(ps, '?')
    if (lazy) ps.i++
    if (_at(ps, '*') || _at(ps, '+') || _at(ps, '?')) { _fail(ps, "multiple repeat"); return }
    if (hi >= 0 && hi < lo) { _fail(ps, "bad repeat range"); return }
    if (lo > 1000 || hi > 1000) { _fail(ps, "repeat count above 1000"); return }

    ds.vector<_inst> atom = {}   // jumps are relative, so copies of it still work
    for (let k in from..ps.p->prog.count) atom.push(ps.p->prog.items[k])
    ps.p->prog.count = from
    int n = atom.count
    for (let r in 0..lo) for (let ins in atom) ps.p->prog.push(ins)
    if (hi < 0 && lo > 0) _split(ps, -n, 1, lazy)          // a+: a, then back for more
    else if (hi < 0)                                       // a*: split, a, jump back
    {
        _split(ps, 1, n + 2, lazy)
        for (let ins in atom) ps.p->prog.push(ins)
        _emit(ps, _JMP, -(n + 1))
    }
    else
    {
        ds.vector<int> splits = {}                         // a{0,3}: (a(a(a)?)?)?
        for (let r in lo..hi)
        {
            splits.push(_emit(ps, _SPLIT))
            for (let ins in atom) ps.p->prog.push(ins)
        }
        int stop = ps.p->prog.count
        for (let k in splits)
        {
            _inst * ins = &ps.p->prog.items[k]
            ins->x = lazy ? stop - k : 1
            ins->y = lazy ? 1 : stop - k
        }
    }
}

void _seq(_parser & ps)
{
    while (ps.i < ps.n && !ps.err && !_at(ps, '|') && !_at(ps, ')'))
    {
        int from = ps.p->prog.count
        _atom(ps)
        _repeat(ps, from)
    }
}

void _alt(_parser & ps)   // a|b: split to a or b; a jumps over b
{
    int from = ps.p->prog.count
    _seq(ps)
    if (!_at(ps, '|') || ps.err) return
    ps.i++
    ps.p->prog.insert(from, _inst{_SPLIT, 1, 0})
    int j = _emit(ps, _JMP)
    _alt(ps)
    ps.p->prog[from].y = j + 1 - from
    ps.p->prog[j].x = ps.p->prog.count - j
}

char * _build(pattern & p, const char * src)   // null, or what is wrong (a fresh string)
{
    _parser ps = {src, 0, len(src), &p, false, null}
    if (starts_with(src, "(?i)")) { ps.icase = true; ps.i = 4 }
    _emit(ps, _SAVE, 0)
    _alt(ps)
    if (ps.i < ps.n) _fail(ps, "unbalanced )")
    _emit(ps, _SAVE, 1)
    _emit(ps, _MATCH)
    return ps.err
}

// a bad pattern stops the program with what's wrong; see is_valid() for
// patterns that come from users
pattern compile(const char * src)
{
    pattern p = {}
    char * err = _build(p, src)
    if (err) __panic(f"regex: {err}")
    return p
}

// does src compile as a pattern?
bool is_valid(const char * src)
{
    pattern p = {}
    char * err = _build(p, src)
    free(err)
    return err == null
}

// ---- matching -------------------------------------------------------------------

// the state of one or more searches over one string: which (instruction,
// position) pairs are known to fail, and the backtracking stack
struct _matcher { pattern * p; const char * s; int n; char * seen; ds.vector<int> stack }
void _on_destroy(_matcher & mt) { free(mt.seen) }

_matcher _matcher_for(pattern & p, const char * s)
{
    int n = len(s)
    return _matcher{&p, s, n, alloc(p.prog.count * (n + 1) / 8 + 1), ds.vector<int>{}}
}

bool _word_at(_matcher & mt, int i)
{
    if (i < 0 || i >= mt.n) return false
    int c = mt.s[i]
    return _alpha(c) || (c >= '0' && c <= '9') || c == '_'
}

// one attempt starting at `at`; full: only a match that reaches the end counts
bool _run(_matcher & mt, int at, int * caps, bool whole)
{
    pattern * p = mt.p
    let st = &mt.stack
    st->clear()
    st->push(0); st->push(at)
    while (st->count)
    {
        int b = st->pop()
        int a = st->pop()
        if (a < 0) { caps[-a - 1] = b; continue }   // undo a SAVE
        int pc = a, sp = b
        while (true)
        {
            int bit = pc * (mt.n + 1) + sp
            if ((((int)mt.seen[bit >> 3] >> (bit & 7)) & 1) != 0) break
            mt.seen[bit >> 3] |= (char)(1 << (bit & 7))
            _inst ins = p->prog.items[pc]
            int op = ins.op
            if (op == _CHAR || op == _ANY || op == _SET)
            {
                if (sp >= mt.n) break
                int c = mt.s[sp]
                if (op == _CHAR && c != ins.x) break
                if (op == _ANY && c == '\n') break
                if (op == _SET && !_in(p->sets.items[ins.x], c)) break
                pc++
                sp++
            }
            else if (op == _SPLIT) { st->push(pc + ins.y); st->push(sp); pc += ins.x }
            else if (op == _JMP) pc += ins.x
            else if (op == _SAVE)
            {
                st->push(-ins.x - 1); st->push(caps[ins.x])
                caps[ins.x] = sp
                pc++
            }
            else if (op == _MATCH)
            {
                if (whole && sp != mt.n) break
                return true
            }
            else
            {
                bool ok = op == _BOL ? sp == 0 : op == _EOL ? sp == mt.n
                        : (_word_at(mt, sp - 1) != _word_at(mt, sp)) == (op == _WORD)
                if (!ok) break
                pc++
            }
        }
    }
    return false
}

// the leftmost match at or after `from`; m.count 0 when there is none
bool _next(_matcher & mt, int from, found & m, bool whole = false)
{
    m.text = mt.s
    m.count = 0
    int caps[64]
    for (let at in from..(whole ? from : mt.n) + 1)
    {
        for (let k in 0..64) caps[k] = -1
        if (!_run(mt, at, caps, whole)) continue
        m.count = mt.p->groups + 1
        for (let k in 0..64) m.spans[k] = caps[k]
        int stop = caps[1]   // the next search may pass these again: they only
        for (let pc in 0..mt.p->prog.count)   // looked tried because this one matched
        {
            int bit = pc * (mt.n + 1) + stop
            mt.seen[bit >> 3] &= (char)~(1 << (bit & 7))
        }
        return true
    }
    return false
}

found search(pattern & p, const char * s, int from = 0)   // the first match anywhere
{
    found m = {}
    m.text = s
    if (from < 0 || from > len(s)) return m
    let mt = _matcher_for(p, s)
    _next(mt, from, m)
    return m
}

bool test(pattern & p, const char * s) => search(p, s).count > 0   // a match anywhere?

bool full(pattern & p, const char * s)   // does the whole string match?
{
    found m = {}
    let mt = _matcher_for(p, s)
    return _next(mt, 0, m, true)
}

// every match, left to right: for (let m in re.matches(s)) println(m.start())
// it keeps its own copy of the pattern: regex.compile("x").matches(s) is fine
struct match_iter { pattern own; _matcher mt; found cur; int from }
// iterate over every match: for (let m in re.matches(s)) println(m)
match_iter matches(pattern & p, const char * s)
{
    pattern own = {ds.to_vector(ds.view(p.prog)), ds.to_vector(ds.view(p.sets)), p.groups}
    return match_iter{own, _matcher_for(p, s), found{}, 0}
}
// the next match of the iterator (for-in calls it), null when done
found * __next__(match_iter & it)
{
    it.mt.p = &it.own   // (the iterator may have moved since)
    if (it.from > it.mt.n || !_next(it.mt, it.from, it.cur)) return null
    let a = it.cur.spans[0], b = it.cur.spans[1]
    it.from = b > a ? b : b + 1   // an empty match: step past it
    return &it.cur
}

ds.vector<char *> find_all(pattern & p, const char * s)   // the matched texts (free with free_all)
{
    ds.vector<char *> out = {}
    for (let m in matches(p, s)) out.push(group(m))
    return out
}

// how many non-overlapping matches s has
int count(pattern & p, const char * s)
{
    int n = 0
    for (let m in matches(p, s)) n++
    return n
}

// a fresh string with every match replaced by `with`, where \0 .. \9 insert
// that group's text and \\ a backslash
char * replace(pattern & p, const char * s, const char * with)
{
    __sb_t b = {0}
    int done = 0
    for (let m in matches(p, s))
    {
        __sb_put(b, s + done, m.spans[0] - done)
        for (const char * w = with; *w; w++)
        {
            int g = w[1] - '0'
            if (*w == '\\' && g >= 0 && g <= 9 && g < m.count)
            {
                if (m.spans[2 * g] >= 0) __sb_put(b, s + m.spans[2 * g], m.spans[2 * g + 1] - m.spans[2 * g])
                w++
            }
            else if (*w == '\\' && w[1] == '\\') { __sb_char(b, '\\'); w++ }
            else __sb_char(b, *w)
        }
        done = m.spans[1]
    }
    __sb_add(b, s + done)
    return __sb_finish(b)
}

// the text between matches (empty matches don't split). free with free_all
ds.vector<char *> split(pattern & p, const char * s)
{
    ds.vector<char *> out = {}
    int done = 0
    for (let m in matches(p, s))
    {
        if (m.spans[1] == m.spans[0]) continue
        out.push(substr(s, done, m.spans[0] - done))
        done = m.spans[1]
    }
    out.push(to_str(s + done))
    return out
}

// one-off use, compiling the pattern each time
bool test(const char * pat, const char * s)
{
    let p = compile(pat)
    return test(p, s)
}
// replace every match of pattern pat in s with `with` (\1 is group 1): a fresh string
char * replace(const char * pat, const char * s, const char * with)
{
    let p = compile(pat)
    return replace(p, s, with)
}

// ---- a match ----------------------------------------------------------------------

// where group g (0: the whole match) starts in the text, -1 when it didn't take part
int start(found & m, int g = 0) => g >= 0 && g < m.count ? m.spans[2 * g] : -1
// where group g (0: the whole match) ends in the text, -1 when it didn't take part
int end(found & m, int g = 0) => g >= 0 && g < m.count ? m.spans[2 * g + 1] : -1

// group g's text, a fresh string: "" when the group didn't take part
char * group(found & m, int g = 0)
{
    if (g < 0 || g >= m.count) __panic(m.count ? f"regex: no group {g}" : "regex: group() of no match")
    int a = m.spans[2 * g]
    return a < 0 ? to_str("") : substr(m.text, a, m.spans[2 * g + 1] - a)
}

bool __bool__(found & m) => m.count > 0   // if (m): did it match?
char * __str__(found & m) => m.count ? group(m) : to_str("no match")   // println(m): the matched text, or "no match"
