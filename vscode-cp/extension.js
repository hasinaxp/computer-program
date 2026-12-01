// vscode support for the computer program language (.cp).
//
// everything here is a light text scanner, not a parser: the real checking is
// done by the compiler itself (`cpc --check --stdin file.cp`), whose errors
// become diagnostics. the scanner indexes top level declarations (functions,
// structs + fields, enums + members, typedefs, defines, globals) per file and
// guesses local variable types well enough for `.` completion and hovers.

const vscode = require('vscode');
const cp = require('child_process');
const fs = require('fs');
const path = require('path');
const os = require('os');

const KEYWORDS = ['if', 'else', 'while', 'for', 'in', 'return', 'break', 'continue', 'struct', 'let',
    'switch', 'case', 'default', 'sizeof', 'match', 'true', 'false', 'null', 'template', 'operator',
    'fn', 'import', 'from', 'as', 'submodule', 'define', 'defer', 'enum', 'const', 'typedef', 'extern'];
const TYPES = ['int', 'uint', 'float', 'char', 'bool', 'void', 'byte', 'bytes',
               'int8', 'int16', 'int32', 'uint16', 'uint32', 'float32',
               'f32x4', 'f64x2', 'i8x16', 'u8x16', 'i16x8', 'u16x8', 'i32x4', 'u32x4', 'i64x2', 'u64x2'];
const NOT_TYPES = new Set(['return', 'else', 'case', 'if', 'while', 'for', 'in', 'match', 'defer',
    'switch', 'default', 'break', 'continue', 'sizeof', 'true', 'false', 'null', 'import', 'from', 'define']);
const KEYWORD_DOCS = {
    let: 'Declares a variable whose type is inferred from its initializer: `let x = 42`.',
    defer: 'Runs a statement when the enclosing scope exits (on every path, including `?` returns).',
    match: 'Matches a tagged union: one arm per member (`name(a, b) => ...`) or `else =>`. Exhaustive; arms bind references.',
    fn: 'Function type: `fn(int, int) -> int`. Function values are records [code, captures...].',
    template: 'Generic declaration: `template<T> T max(T a, T b) => a > b ? a : b`.',
    enum: 'Enum constants, or a tagged union when members carry values: `enum shape { circle(float r), empty }`.',
    struct: 'Record type: `struct pt_t { int x; int y }`. Built with `pt_t{1, 2}` or `{.x = 1}`.',
    import: 'Loads module `name.cp` once (next to this file, then the lib dir): `import "geometry"` then `geometry.dist(a, b)`; `import "x" as y` renames it. `_names` stay private.',
    from: 'Takes names from a module unqualified: `from "geometry" import point_t, dist`.',
    submodule: 'A module inside a module: `submodule path { ... }` in files.cp is `files.path`. It sees the enclosing module\'s names.',
    define: 'Object-like macro: every later NAME token is replaced by the rest of the line.',
    operator: 'Operator overload: `pt_t operator+(pt_t a, pt_t b) => {a.x + b.x, a.y + b.y}`.',
    const: 'Read-only: `const char * s` cannot be written through.',
    sizeof: '`sizeof(T)`: size of a type in bytes.',
    int: '64 bit signed integer.', uint: '64 bit unsigned integer.', float: '64 bit double.',
    char: '8 bit character (note: `\'a\'` literals are int).', byte: '8 bit unsigned.', bool: 'true / false.',
    bytes: 'Byte buffer type.', void: 'No value.',
    int8: '8 bit signed (C\'s signed char).', int16: '16 bit signed (C\'s short).', int32: '32 bit signed (C\'s int).',
    uint16: '16 bit unsigned.', uint32: '32 bit unsigned (C\'s unsigned).', float32: '32 bit float (C\'s float).',
    f32x4: 'SIMD vector: 4 float32 lanes (16 bytes, SSE). Operators work lane by lane; compares give an i32x4 mask.',
    f64x2: 'SIMD vector: 2 float lanes.', i8x16: 'SIMD vector: 16 int8 lanes.', u8x16: 'SIMD vector: 16 byte lanes.',
    i16x8: 'SIMD vector: 8 int16 lanes.', u16x8: 'SIMD vector: 8 uint16 lanes.', i32x4: 'SIMD vector: 4 int32 lanes.',
    u32x4: 'SIMD vector: 4 uint32 lanes.', i64x2: 'SIMD vector: 2 int lanes.', u64x2: 'SIMD vector: 2 uint lanes.',
    extern: '`extern "lib" { ... }`: C functions from a library; `extern fn(...) -> T`: a C function pointer.',
};

// ---------------------------------------------------------------------------
// scanning
// ---------------------------------------------------------------------------

// blank out comments and string contents (keeping offsets and newlines), and
// collect line comments so declarations can show them as docs.
function strip(text) {
    const out = text.split('');
    const comments = []; // [start, end) of each // comment
    const n = text.length;
    const blank = (a, b) => { for (let k = a; k < b && k < n; k++) if (out[k] !== '\n') out[k] = ' '; };
    let i = 0;
    while (i < n) {
        const c = text[i], d = text[i + 1];
        if (c === '/' && d === '/') {
            let j = text.indexOf('\n', i); if (j < 0) j = n;
            comments.push([i, j]); blank(i, j); i = j;
        } else if (c === '/' && d === '*') {
            let j = text.indexOf('*/', i + 2); j = j < 0 ? n : j + 2;
            blank(i, j); i = j;
        } else if (c === 'f' && d === '"' && !/\w/.test(text[i - 1] || '')) {
            let j = i + 2, depth = 0;
            while (j < n) {
                const e = text[j];
                if (e === '\\') { j += 2; continue; }
                if (depth === 0) { if (e === '"') break; if (e === '{') depth = 1; j++; continue; }
                if (e === '"' || e === '\'') { // literal inside a hole
                    j++;
                    while (j < n && text[j] !== e && text[j] !== '\n') j += text[j] === '\\' ? 2 : 1;
                    j++; continue;
                }
                if (e === '{') depth++; else if (e === '}') depth--;
                j++;
            }
            blank(i + 2, j); i = j + 1;
        } else if (c === '"' || c === '\'') {
            let j = i + 1;
            while (j < n && text[j] !== c && text[j] !== '\n') j += text[j] === '\\' ? 2 : 1;
            blank(i + 1, j); i = j + 1;
        } else i++;
    }
    return { s: out.join(''), comments };
}

function matchClose(s, open) {
    const o = s[open], c = o === '(' ? ')' : o === '{' ? '}' : o === '[' ? ']' : '>';
    let depth = 0;
    for (let k = open; k < s.length; k++) {
        if (s[k] === o) depth++;
        else if (s[k] === c && --depth === 0) return k;
    }
    return s.length - 1;
}

// split on `sep` outside (), [], {}, <>
function splitTop(text, seps) {
    const parts = []; let depth = 0, start = 0;
    for (let k = 0; k < text.length; k++) {
        const ch = text[k];
        if ('([{<'.includes(ch)) depth++;
        else if (')]}>'.includes(ch) && !(ch === '>' && text[k - 1] === '-')) depth = Math.max(0, depth - 1);
        else if (depth === 0 && seps.includes(ch)) { parts.push([start, text.slice(start, k)]); start = k + 1; }
    }
    parts.push([start, text.slice(start)]);
    return parts;
}

// "char * name = x" -> { type: 'char *', name: 'name', nameAt }
function parseVarDecl(piece, prevType) {
    let t = piece;
    const eq = splitTop(t, '=');
    if (eq.length > 1 && t[eq[1][0]] !== '=' && t[eq[1][0] - 2] !== '=' && t[eq[1][0] - 2] !== '!') t = eq[0][1];
    t = t.replace(/\s*(\[[^\]]*\]\s*)+$/, '');
    const m = /([A-Za-z_]\w*)\s*$/.exec(t);
    if (!m) return null;
    let type = t.slice(0, m.index).trim();
    if (!type) { if (!prevType) return null; type = prevType; }
    if (/[=(]/.test(type) && !/^(const\s+)?fn\s*\(/.test(type)) return null;
    if (NOT_TYPES.has(type.split(/\s/)[0])) return null;
    return { type, name: m[1], nameAt: m.index };
}

function baseType(t) {
    if (!t) return '';
    return t.replace(/\bconst\b/g, '').replace(/<.*>/, '').replace(/[*&\[\]\s]/g, '').trim();
}

function parseFile(text) {
    const { s, comments } = strip(text);
    const lineStarts = [0];
    for (let k = 0; k < text.length; k++) if (text[k] === '\n') lineStarts.push(k + 1);
    const lineOf = (off) => { let lo = 0, hi = lineStarts.length - 1; while (lo < hi) { const mid = (lo + hi + 1) >> 1; if (lineStarts[mid] <= off) lo = mid; else hi = mid - 1; } return lo; };
    const posOf = (off) => { const l = lineOf(off); return new vscode.Position(l, off - lineStarts[l]); };
    const lines = text.split('\n'), slines = s.split('\n');
    const commentOnLine = new Map();
    for (const [a, b] of comments) commentOnLine.set(lineOf(a), text.slice(a + 2, b).trim());

    const docFor = (line) => {
        const out = [];
        for (let l = line - 1; l >= 0 && /^\s*\/\//.test(lines[l]); l--) out.unshift(lines[l].replace(/^\s*\/\/\s?/, ''));
        const trailing = commentOnLine.get(line);
        if (trailing && !/^\s*\/\//.test(lines[line])) out.push(trailing);
        return out.join('\n');
    };

    // brace depth at each line start; a `submodule name {` block doesn't
    // count, its lines are top level with sub = "name" (nested: "a.b")
    const depth = [], subOf = []; let d = 0, li = 0;
    const stack = []; // per open brace: the submodule name or null
    depth.push(0); subOf.push('');
    const subPath = () => stack.filter((x) => x).join('.');
    for (let k = 0; k < s.length; k++) {
        if (s[k] === '{') {
            const m = d === 0 ? /\bsubmodule\s+([A-Za-z_]\w*)\s*$/.exec(s.slice(Math.max(0, k - 80), k)) : null;
            stack.push(m ? m[1] : null);
            if (!m) d++;
        } else if (s[k] === '}') { if (stack.pop() === null) d = Math.max(0, d - 1); }
        else if (s[k] === '\n') { li++; depth[li] = d; subOf[li] = subPath(); }
    }

    const symbols = [], includes = [];
    let curSub = '';
    const sym = (o) => { if (curSub) o.sub = curSub; symbols.push(o); return o; };
    for (let i = 0; i < slines.length; i++) {
        if (depth[i] !== 0) continue;
        const L = slines[i], O = lines[i], base = lineStarts[i];
        curSub = subOf[i] || '';
        let m;
        if ((m = /^(\s*submodule\s+)([A-Za-z_]\w*)/.exec(L))) {
            const at = base + m[1].length, ob = s.indexOf('{', at);
            sym({ kind: 'module', name: m[2], detail: `submodule ${m[2]}`, doc: docFor(i),
                sel: [at, at + m[2].length], range: [base, ob < 0 ? at : matchClose(s, ob) + 1] });
            continue;
        }
        if ((m = /^\s*(?:import\s+"([^"]*)"(?:\s+as\s+([A-Za-z_]\w*))?|from\s+"([^"]*)"\s+import\b)/.exec(O))) {
            const name = m[1] || m[3];
            includes.push({ name, line: i, alias: m[1] ? (m[2] || name.split('/').pop().replace(/\.cp$/, '')) : null });
            continue;
        }
        if ((m = /^(\s*define\s+)([A-Za-z_]\w*)\s*(.*)$/.exec(O))) {
            const at = base + m[1].length;
            sym({ kind: 'define', name: m[2], detail: `define ${m[2]} ${m[3].replace(/\s*\/\/.*$/, '')}`, doc: docFor(i),
                sel: [at, at + m[2].length], range: [base, base + O.length] });
            continue;
        }
        if ((m = /^(\s*(?:template\s*<[^>]*>\s*)?(struct|enum)\s+)([A-Za-z_]\w*)/.exec(L))) {
            const at = base + m[1].length, kind = m[2];
            const ob = s.indexOf('{', at);
            if (ob < 0 || (s.slice(at, ob).includes(';'))) continue;
            const cb = matchClose(s, ob);
            const head = text.slice(base, ob).trim();
            const container = sym({ kind, name: m[3], detail: head, doc: docFor(i),
                sel: [at, at + m[3].length], range: [base, cb + 1], children: [] });
            const body = s.slice(ob + 1, cb);
            if (kind === 'struct') {
                for (const [pOff, piece] of splitTop(body, ';\n')) {
                    let prevType = null;
                    for (const [qOff, q] of splitTop(piece, ',')) {
                        const v = parseVarDecl(q, prevType);
                        if (!v) break;
                        prevType = v.type;
                        const nat = ob + 1 + pOff + qOff + v.nameAt;
                        container.children.push({ kind: 'field', name: v.name, type: v.type, parent: m[3],
                            detail: `${v.type} ${v.name}`, doc: docFor(lineOf(nat)), sel: [nat, nat + v.name.length], range: [nat, nat + v.name.length] });
                    }
                }
            } else {
                for (const [pOff, piece] of splitTop(body, ',')) {
                    const mm = /^(\s*)([A-Za-z_]\w*)\s*(\([^)]*\))?\s*(=\s*[^,]*)?/.exec(piece);
                    if (!mm) continue;
                    const nat = ob + 1 + pOff + mm[1].length;
                    container.children.push({ kind: 'member', name: mm[2], parent: m[3], params: mm[3] ? mm[3].slice(1, -1) : null,
                        detail: `${m[3]}.${mm[2]}${mm[3] ? mm[3].replace(/\s+/g, ' ') : ''}${mm[4] ? ' ' + mm[4].trim() : ''}`,
                        doc: docFor(lineOf(nat)), sel: [nat, nat + mm[2].length], range: [nat, nat + mm[2].length] });
                }
            }
            continue;
        }
        if ((m = /^(\s*typedef\s+(.*\S)\s+)([A-Za-z_]\w*)\s*;?\s*$/.exec(L))) {
            const at = base + m[1].length;
            sym({ kind: 'typedef', name: m[3], type: m[2], detail: O.trim().replace(/\s*\/\/.*$/, ''), doc: docFor(i), sel: [at, at + m[3].length], range: [base, base + L.length] });
            continue;
        }
        m = /^(\s*(?:template\s*<[^>]*>\s*)?)((?:[\w<>*&,.\s]|\[\])*?)\b(operator\s*(?:\[\]|[-+*\/%<>=!&|^~]+)|[A-Za-z_]\w*)\s*(<[^>(]*>)?\s*\(/.exec(L);
        if (m && !NOT_TYPES.has(m[3]) && m[3] !== 'fn' && !m[2].includes('=')) {
            const open = base + m[0].length - 1, close = matchClose(s, open);
            const after = s.slice(close + 1).match(/^\s*(\{|=>)/);
            if (after) {
                let end;
                if (after[1] === '{') end = matchClose(s, close + 1 + after[0].length - 1) + 1;
                else { end = s.indexOf('\n', close); if (end < 0) end = s.length; }
                const at = base + m[1].length + m[2].length;
                const params = [];
                const ptext = s.slice(open + 1, close);
                if (ptext.trim() && ptext.trim() !== 'void')
                    for (const [, p] of splitTop(ptext, ',')) {
                        const pt = p.trim();
                        if (pt.startsWith('...')) { params.push({ type: '...', name: pt.slice(3).trim(), text: pt }); continue; }
                        const v = parseVarDecl(pt);
                        params.push({ type: v ? v.type : '', name: v ? v.name : pt, text: pt });
                    }
                const sig = text.slice(base, close + 1).replace(/\s+/g, ' ').trim();
                sym({ kind: 'function', name: m[3].replace(/\s+/g, ''), result: m[2].trim(), params, detail: sig + (after[1] === '=>' && !m[2].trim() ? ' => …' : ''),
                    doc: docFor(i), sel: [at, at + m[3].length], range: [base, end] });
                continue;
            }
        }
        if (/^\S/.test(L) && L.trim()) { // globals sit in column 0
            if ((m = /^let\s+([A-Za-z_]\w*)\s*(=\s*(.*))?/.exec(L))) {
                const at = base + L.indexOf(m[1], 3);
                sym({ kind: 'global', name: m[1], type: inferInit(m[3] || ''), detail: O.trim().replace(/\s*\/\/.*$/, ''), doc: docFor(i), sel: [at, at + m[1].length], range: [base, base + L.length] });
                continue;
            }
            let prev = null;
            for (const [pOff, piece] of splitTop(L, ';')) for (const [qOff, q] of splitTop(piece, ',')) {
                const v = parseVarDecl(q, prev);
                if (!v) break;
                prev = v.type;
                const at = base + pOff + qOff + v.nameAt;
                sym({ kind: 'global', name: v.name, type: v.type, detail: `${v.type} ${v.name}`, doc: docFor(i), sel: [at, at + v.name.length], range: [base, base + L.length] });
            }
        }
    }
    return { text, s, symbols, includes, posOf, lineOf, lineStarts };
}

// "T{...}" / "f(...)" / literal -> a type name guess
function inferInit(init) {
    init = init.trim();
    let m;
    if ((m = /^([A-Za-z_]\w*)\s*(<[^>]*>)?\s*\{/.exec(init))) return m[1];
    if ((m = /^([A-Za-z_]\w*)\s*(<[^>]*>)?\s*\(/.exec(init))) return { call: m[1] };
    if (/^f?"/.test(init)) return 'char *';
    if (/^\d+\.\d|^\d+e/i.test(init)) return 'float';
    if (/^(0x[0-9a-f]+|\d+)u\b/i.test(init)) return 'uint';
    if (/^-?(0x[0-9a-f]+|\d+)\b|^'/i.test(init)) return 'int';
    if (/^(true|false)\b/.test(init)) return 'bool';
    if ((m = /^\(([^)]*)\)\s*[A-Za-z_(]/.exec(init)) && !/,/.test(m[1])) return m[1];
    return '';
}

// ---------------------------------------------------------------------------
// index: one parse per file, refreshed on change
// ---------------------------------------------------------------------------

const index = new Map(); // fsPath -> parsed file

function parseDoc(doc) {
    const key = doc.uri.fsPath;
    const cached = index.get(key);
    if (cached && cached.version === doc.version && cached.fromDoc) return cached;
    const p = parseFile(doc.getText());
    p.version = doc.version; p.fromDoc = true; p.uri = doc.uri;
    if (!cached || cached.includes.map((x) => x.name).join() !== p.includes.map((x) => x.name).join()) scopeCache.clear();
    index.set(key, p);
    return p;
}

function parsePath(file) {
    const open = vscode.workspace.textDocuments.find((d) => d.uri.fsPath === file);
    if (open) return parseDoc(open);
    let st; try { st = fs.statSync(file); } catch (e) { index.delete(file); return null; }
    const cached = index.get(file);
    if (cached && !cached.fromDoc && cached.mtime === st.mtimeMs) return cached;
    const p = parseFile(fs.readFileSync(file, 'utf8'));
    p.mtime = st.mtimeMs; p.uri = vscode.Uri.file(file);
    index.set(file, p);
    return p;
}

function compilerPath(docPath) {
    const cfg = vscode.workspace.getConfiguration('cp').get('compilerPath');
    if (cfg) return cfg;
    const exe = process.platform === 'win32' ? 'cpc.exe' : 'cpc';
    for (const f of vscode.workspace.workspaceFolders || []) {
        const c = path.join(f.uri.fsPath, exe);
        if (fs.existsSync(c)) return c;
    }
    if (docPath) for (let dir = path.dirname(docPath); ; dir = path.dirname(dir)) {
        const c = path.join(dir, exe);
        if (fs.existsSync(c)) return c;
        if (path.dirname(dir) === dir) break;
    }
    return exe;
}

function libDirs(docPath) {
    const dirs = [];
    const args = vscode.workspace.getConfiguration('cp').get('extraArgs') || [];
    const li = args.indexOf('--lib');
    if (li >= 0 && args[li + 1]) dirs.push(path.resolve(path.dirname(docPath), args[li + 1]));
    const c = compilerPath(docPath);
    if (path.isAbsolute(c)) dirs.push(path.join(path.dirname(c), 'lib'));
    return dirs;
}

function resolveInclude(name, fromPath) {
    const file = name.endsWith('.cp') ? name : name + '.cp';
    for (const dir of [path.dirname(fromPath), ...libDirs(fromPath)]) {
        const p = path.join(dir, file);
        if (fs.existsSync(p)) return p;
    }
    return null;
}

// the files visible from `file`: itself, its includes (transitively), and std
const scopeCache = new Map(); // file -> { at, files }
function scopeFiles(file) {
    const hit = scopeCache.get(file);
    if (hit && Date.now() - hit.at < 2000) return hit.files;
    const files = computeScope(file);
    scopeCache.set(file, { at: Date.now(), files });
    return files;
}

function computeScope(file) {
    const seen = new Set(), order = [];
    const visit = (f) => {
        if (!f || seen.has(f)) return;
        seen.add(f);
        const p = parsePath(f);
        if (!p) return;
        order.push(f);
        for (const inc of p.includes) visit(resolveInclude(inc.name, f));
    };
    visit(file);
    visit(resolveInclude('std', file));
    return order;
}

function* allSymbols(files) {
    for (const f of files) {
        const p = parsePath(f);
        if (!p) continue;
        for (const s of p.symbols) {
            yield [s, p];
            if (s.children) for (const c of s.children) yield [c, p];
        }
    }
}

function findSymbols(name, file, kinds) {
    const ok = (s) => s.name === name && (!kinds || kinds.includes(s.kind));
    let found = [...allSymbols(scopeFiles(file))].filter(([s]) => ok(s));
    if (found.length) return found;
    const others = [...index.keys()].filter((f) => f !== file);
    return [...allSymbols(others)].filter(([s]) => ok(s));
}

function findStruct(name, file) {
    const b = baseType(name);
    for (const [s, p] of allSymbols(scopeFiles(file))) {
        if (s.name !== b) continue;
        if (s.kind === 'struct' || s.kind === 'enum') return [s, p];
        if (s.kind === 'typedef' && baseType(s.type) !== b) return findStruct(s.type, file);
    }
    return null;
}

function locOf(sym, p) {
    return new vscode.Location(p.uri, new vscode.Range(p.posOf(sym.sel[0]), p.posOf(sym.sel[1])));
}

// ---------------------------------------------------------------------------
// locals: the nearest declaration of `name` before `offset` in the enclosing
// top level declaration (parameters count)
// ---------------------------------------------------------------------------

function enclosing(p, offset) {
    for (const s of p.symbols) if (s.kind === 'function' && s.range[0] <= offset && offset <= s.range[1]) return s;
    return null;
}

// is the identifier `name` at `at` a declaration? -> { name, type, at, line }
function declAt(s, at, name) {
    {
        const m = { index: at };
        const ls = s.lastIndexOf('\n', m.index) + 1;
        const before = s.slice(ls, m.index), after = s.slice(m.index + name.length, m.index + name.length + 80);
        let type = null, mm;
        if (/\blet\s+$/.test(before)) {
            const init = /^\s*=\s*(.*)/.exec(after.split('\n')[0]);
            type = init ? inferInit(init[1]) : '';
        } else if (/^\s+in\b/.test(after) && (mm = /\bfor\s*\(\s*(.*?)\s*$/.exec(before))) // for (const T& x in c)
            type = /\blet\b/.test(mm[1]) ? '' : mm[1];
        else if ((mm = /((?:const\s+)?(?:fn\s*\([^)]*\)\s*->\s*)?[A-Za-z_]\w*(?:\s*<[^>]*>)?(?:\s*[*&])*)\s*$/.exec(before))
            && /\s|[*&>]$/.test(before.slice(-1) || ' ') && /^\s*(=(?!=)|;|,|\)|\[|$|\n)/.test(after)
            && !NOT_TYPES.has(mm[1].trim().split(/\s/)[0]) && !/[.\w]$/.test(before.slice(0, mm.index).trimEnd())) {
            type = mm[1].trim();
        }
        if (type === null) return null;
        const le = s.indexOf('\n', at);
        return { name, type, at, line: s.slice(ls, le < 0 ? s.length : le).trim() };
    }
}

function findLocal(p, offset, name) {
    if (!/^[A-Za-z_]\w*$/.test(name)) return null; // operator+ etc.
    const fn = enclosing(p, offset);
    if (!fn) return null;
    const re = new RegExp(`\\b${name}\\b`, 'g');
    re.lastIndex = fn.range[0];
    let best = null, m;
    while ((m = re.exec(p.s)) && m.index < offset)
        if (m.index !== fn.sel[0]) best = declAt(p.s, m.index, name) || best;
    return best;
}

function resolveTypeName(t, file) {
    if (t && typeof t === 'object' && t.call) { // let x = f(...)
        const st = findStruct(t.call, file);
        if (st) return st[0].name;
        const fns = findSymbols(t.call, file, ['function']);
        return fns.length ? baseType(fns[0][0].result) : '';
    }
    return baseType(t);
}

// type of the receiver chain ending just before `dotAt` ("a.b[i].c")
function receiverType(p, dotAt, file) {
    const before = p.s.slice(Math.max(0, dotAt - 200), dotAt);
    const m = /([A-Za-z_]\w*(?:\s*\[[^\]]*\])*(?:\s*\.\s*[A-Za-z_]\w*(?:\s*\[[^\]]*\])*)*)\s*$/.exec(before);
    if (!m) return null;
    const parts = m[1].split('.').map((x) => x.replace(/\[.*$/, '').trim());
    let type;
    const local = findLocal(p, dotAt, parts[0]);
    if (local) type = resolveTypeName(local.type, file);
    else {
        const g = findSymbols(parts[0], file, ['global']);
        type = g.length ? resolveTypeName(g[0][0].type, file) : '';
    }
    for (const field of parts.slice(1)) {
        const st = findStruct(type, file);
        const f = st && st[0].children.find((c) => c.name === field);
        if (!f) return null;
        type = baseType(f.type);
    }
    return type;
}

// ---------------------------------------------------------------------------
// providers
// ---------------------------------------------------------------------------

function wordAt(doc, pos) {
    const r = doc.getWordRangeAtPosition(pos, /operator\s*(\[\]|[-+*\/%<>=!&|^~]+)|[A-Za-z_]\w*/);
    return r ? { word: doc.getText(r).replace(/\s+/g, ''), range: r } : null;
}

function memberContext(p, offset) {
    // is the word at offset preceded by "expr." ? returns the dot offset
    let k = offset;
    while (k > 0 && /\w/.test(p.s[k - 1])) k--;
    let j = k - 1;
    while (j >= 0 && /[ \t]/.test(p.s[j])) j--;
    return p.s[j] === '.' && p.s[j - 1] !== '.' ? j : -1;
}

function definitions(doc, pos) {
    const p = parseDoc(doc), file = doc.uri.fsPath;
    const line = doc.lineAt(pos.line).text;
    const inc = /^\s*include\s+"([^"]*)"/.exec(line);
    if (inc) {
        const f = resolveInclude(inc[1], file);
        return f ? [{ loc: new vscode.Location(vscode.Uri.file(f), new vscode.Position(0, 0)), md: '`' + f + '`' }] : [];
    }
    const w = wordAt(doc, pos);
    if (!w) return [];
    const offset = doc.offsetAt(w.range.start);
    const dot = memberContext(p, offset);
    if (dot >= 0) {
        const t = receiverType(p, dot, file);
        const st = t && findStruct(t, file);
        const f = st && st[0].children.find((c) => c.name === w.word);
        if (f) return [{ sym: f, p: st[1] }];
        // UFCS: x.f(...) is f(x, ...)
        return findSymbols(w.word, file, ['function']).map(([s, pp]) => ({ sym: s, p: pp }));
    }
    const local = findLocal(p, offset + w.word.length, w.word);
    if (local) return [{ local, p }];
    return findSymbols(w.word, file).map(([s, pp]) => ({ sym: s, p: pp }));
}

function symbolMarkdown(s, p) {
    const md = new vscode.MarkdownString();
    let code = s.detail;
    if (s.kind === 'struct' || s.kind === 'enum') {
        const full = p.text.slice(s.range[0], s.range[1]);
        code = full.split('\n').length <= 30 ? full.replace(/^\s+/, '') : s.detail + ' { … }';
    }
    md.appendCodeblock(code, 'cp');
    if (s.doc) md.appendMarkdown('\n' + s.doc.replace(/\n/g, '  \n'));
    if (p.uri) md.appendMarkdown(`\n\n*${path.basename(p.uri.fsPath)}:${p.lineOf(s.sel[0]) + 1}*`);
    return md;
}

const KIND = {
    function: vscode.SymbolKind.Function, struct: vscode.SymbolKind.Struct, enum: vscode.SymbolKind.Enum,
    field: vscode.SymbolKind.Field, member: vscode.SymbolKind.EnumMember, typedef: vscode.SymbolKind.TypeParameter,
    define: vscode.SymbolKind.Constant, global: vscode.SymbolKind.Variable, module: vscode.SymbolKind.Module,
};
const CKIND = {
    function: vscode.CompletionItemKind.Function, struct: vscode.CompletionItemKind.Struct, enum: vscode.CompletionItemKind.Enum,
    field: vscode.CompletionItemKind.Field, member: vscode.CompletionItemKind.EnumMember, typedef: vscode.CompletionItemKind.TypeParameter,
    define: vscode.CompletionItemKind.Constant, global: vscode.CompletionItemKind.Variable, module: vscode.CompletionItemKind.Module,
};

function completionFor(s, p, sort) {
    const item = new vscode.CompletionItem({ label: s.name, description: s.kind === 'function' ? s.result || '' : s.type || '' }, CKIND[s.kind]);
    item.detail = s.detail;
    if (s.doc) item.documentation = new vscode.MarkdownString(s.doc);
    item.sortText = sort + s.name;
    return item;
}

const selector = { language: 'cp' };

const providers = {
    definition: {
        provideDefinition(doc, pos) {
            return definitions(doc, pos).map((d) => d.loc || (d.local
                ? new vscode.Location(doc.uri, new vscode.Range(doc.positionAt(d.local.at), doc.positionAt(d.local.at + d.local.name.length)))
                : locOf(d.sym, d.p)));
        },
    },
    hover: {
        provideHover(doc, pos) {
            const defs = definitions(doc, pos);
            const w = wordAt(doc, pos);
            if (!defs.length) {
                if (w && KEYWORD_DOCS[w.word]) return new vscode.Hover(new vscode.MarkdownString(`**${w.word}** — ${KEYWORD_DOCS[w.word]}`), w.range);
                return null;
            }
            if (defs[0].md) return new vscode.Hover(new vscode.MarkdownString(defs[0].md));
            if (defs[0].local) {
                const l = defs[0].local, t = typeof l.type === 'object' ? resolveTypeName(l.type, doc.uri.fsPath) : l.type;
                const md = new vscode.MarkdownString();
                md.appendCodeblock(t ? `${t} ${l.name}` : l.line, 'cp');
                if (t && /^let\b/.test(l.line)) md.appendMarkdown('*inferred*');
                return new vscode.Hover(md, w && w.range);
            }
            const shown = defs.slice(0, 6);
            const mds = shown.map((d) => symbolMarkdown(d.sym, d.p));
            if (defs.length > shown.length) mds.push(new vscode.MarkdownString(`*… ${defs.length - shown.length} more overloads*`));
            return new vscode.Hover(mds, w && w.range);
        },
    },
    symbols: {
        provideDocumentSymbols(doc) {
            const p = parseDoc(doc);
            const range = (r) => new vscode.Range(p.posOf(r[0]), p.posOf(Math.max(r[0], r[1] - 1)));
            const mk = (s) => {
                const ds = new vscode.DocumentSymbol(s.name, s.kind === 'function' ? s.detail.replace(/^.*?\(/, '(') : (s.type || s.kind),
                    KIND[s.kind], range(s.range), range(s.sel));
                if (s.children) ds.children = s.children.map(mk);
                return ds;
            };
            return p.symbols.map(mk);
        },
    },
    workspaceSymbols: {
        provideWorkspaceSymbols(query) {
            const q = query.toLowerCase(), out = [];
            for (const [s, p] of allSymbols([...index.keys()]))
                if (s.name.toLowerCase().includes(q) && out.length < 500)
                    out.push(new vscode.SymbolInformation(s.name, KIND[s.kind], s.parent || '', locOf(s, p)));
            return out;
        },
    },
    completion: {
        provideCompletionItems(doc, pos) {
            const p = parseDoc(doc), file = doc.uri.fsPath, offset = doc.offsetAt(pos);
            const lineText = doc.lineAt(pos.line).text.slice(0, pos.character);
            const inc = /^\s*(?:import|from)\s+"([^"]*)$/.exec(lineText);
            if (inc) { // import "...: list .cp files next to this file and in lib
                const items = new Map();
                for (const dir of [path.dirname(file), ...libDirs(file)]) {
                    let names = []; try { names = fs.readdirSync(dir); } catch (e) { /* none */ }
                    for (const n of names) if (n.endsWith('.cp')) items.set(n.slice(0, -3), new vscode.CompletionItem(n.slice(0, -3), vscode.CompletionItemKind.File));
                }
                return [...items.values()];
            }
            if (offset > 0 && p.s[offset - 1] !== p.text[offset - 1]) return []; // in a string or comment
            const items = [];
            const dot = memberContext(p, offset);
            if (dot >= 0) {
                // module.name / module.sub.name: the (sub)module's public top-level names
                const before = /([A-Za-z_]\w*(?:\s*\.\s*[A-Za-z_]\w*)*)\s*$/.exec(p.s.slice(Math.max(0, dot - 128), dot));
                const chain = before ? before[1].split('.').map((x) => x.trim()) : [];
                const mod = chain.length && p.includes.find((x) => x.alias === chain[0]);
                const mf = mod && resolveInclude(mod.name, file);
                let mp = mf && parsePath(mf), sub = chain.slice(1).join('.');
                if (!mp && chain.length && p.symbols.some((x) => x.kind === 'module' && x.name === chain[0])) {
                    mp = p; // a submodule of this file: path.join inside files.cp
                    const here = p.symbols.find((x) => x.kind === 'function' && x.range[0] <= offset && offset <= x.range[1]);
                    const own = here && here.sub ? here.sub.split('.') : [];
                    for (let n = own.length; n >= 0; n--) {
                        const cand = [...own.slice(0, n), ...chain].join('.');
                        if (p.symbols.some((x) => x.kind === 'module' && [x.sub, x.name].filter(Boolean).join('.') === cand)) { sub = cand; break; }
                    }
                }
                if (mp) return dedupe(mp.symbols.filter((x) => (x.sub || '') === sub && x.kind !== 'field' && !/^_(?!_\w*__$)/.test(x.name))
                    .map((x) => completionFor(x, mp, '0')));
                const t = receiverType(p, dot, file);
                const st = t && findStruct(t, file);
                if (st && st[0].kind === 'struct') for (const f of st[0].children) items.push(completionFor(f, st[1], '0'));
                for (const [s, pp] of allSymbols(scopeFiles(file))) {
                    if (s.kind !== 'function' || !s.params.length) continue;
                    const fits = t && baseType(s.params[0].type) === t;
                    if (t && st && !fits) continue;
                    const item = completionFor(s, pp, fits ? '1' : '2');
                    items.push(item);
                }
                return dedupe(items);
            }
            const fn = enclosing(p, offset);
            if (fn) { // locals and parameters of the enclosing function
                const seen = new Set();
                const re = /\b([A-Za-z_]\w*)\b/g;
                re.lastIndex = fn.range[0];
                let m;
                while ((m = re.exec(p.s)) && m.index < offset) {
                    if (seen.has(m[1]) || m.index === fn.sel[0]) continue;
                    const l = declAt(p.s, m.index, m[1]);
                    if (l) {
                        seen.add(m[1]);
                        const t = typeof l.type === 'object' ? '' : l.type;
                        const it = new vscode.CompletionItem({ label: m[1], description: t }, vscode.CompletionItemKind.Variable);
                        it.sortText = '0' + m[1];
                        items.push(it);
                    }
                }
            }
            for (const [s, pp] of allSymbols(scopeFiles(file))) if (s.kind !== 'field') items.push(completionFor(s, pp, pp === p ? '1' : '2'));
            for (const k of KEYWORDS) { const it = new vscode.CompletionItem(k, vscode.CompletionItemKind.Keyword); it.sortText = '3' + k; items.push(it); }
            for (const k of TYPES) { const it = new vscode.CompletionItem(k, vscode.CompletionItemKind.TypeParameter); it.sortText = '3' + k; items.push(it); }
            return dedupe(items);
        },
    },
    signature: {
        provideSignatureHelp(doc, pos) {
            const p = parseDoc(doc), file = doc.uri.fsPath, offset = doc.offsetAt(pos);
            let depth = 0, commas = 0, k = offset - 1;
            const stop = Math.max(0, offset - 2000);
            for (; k >= stop; k--) {
                const c = p.s[k];
                if (')]}'.includes(c)) depth++;
                else if ('([{'.includes(c)) { if (depth === 0) break; depth--; }
                else if (c === ',' && depth === 0) commas++;
                else if (c === ';') return null;
            }
            if (k < stop || p.s[k] !== '(') return null;
            const before = p.s.slice(Math.max(0, k - 100), k);
            const m = /([A-Za-z_]\w*)\s*(<[^>]*>)?\s*$/.exec(before);
            if (!m) return null;
            const ufcs = /\.\s*$/.test(before.slice(0, m.index));
            let fns = findSymbols(m[1], file, ['function', 'member']).filter(([s]) => s.kind === 'function' || s.params);
            if (!fns.length) return null;
            const help = new vscode.SignatureHelp();
            for (const [s] of fns.slice(0, 20)) {
                const params = s.kind === 'member'
                    ? splitTop(s.params, ',').map(([, t]) => ({ text: t.trim() }))
                    : s.params.slice(ufcs ? 1 : 0).map((x) => ({ text: x.text || `${x.type} ${x.name}` }));
                const label = `${s.kind === 'member' ? s.parent + '.' : (s.result ? s.result + ' ' : '')}${s.name}(${params.map((x) => x.text).join(', ')})`;
                const sig = new vscode.SignatureInformation(label, s.doc ? new vscode.MarkdownString(s.doc) : undefined);
                sig.parameters = params.map((x) => new vscode.ParameterInformation(x.text));
                help.signatures.push(sig);
            }
            help.activeParameter = commas;
            const fit = help.signatures.findIndex((x) => x.parameters.length > commas);
            help.activeSignature = fit < 0 ? 0 : fit;
            return help;
        },
    },
    references: {
        provideReferences(doc, pos, ctx) {
            const w = wordAt(doc, pos);
            if (!w || !/^[A-Za-z_]\w*$/.test(w.word)) return [];
            const p = parseDoc(doc), file = doc.uri.fsPath;
            const out = [];
            const scan = (pp, from, to) => {
                const re = new RegExp(`\\b${w.word}\\b`, 'g');
                re.lastIndex = from;
                let m;
                while ((m = re.exec(pp.s)) && m.index < to)
                    out.push(new vscode.Location(pp.uri, new vscode.Range(pp.posOf(m.index), pp.posOf(m.index + w.word.length))));
            };
            const local = findLocal(p, doc.offsetAt(w.range.end), w.word);
            if (local) { const fn = enclosing(p, local.at); scan(p, fn.range[0], fn.range[1]); return out; }
            // a global name: every file that can see it (workspace files including this one)
            const files = new Set([file, ...index.keys()]);
            for (const f of files) {
                const pp = parsePath(f);
                if (pp && (f === file || scopeFiles(file).includes(f) || scopeFiles(f).includes(file))) scan(pp, 0, pp.s.length);
            }
            return out;
        },
    },
};

function dedupe(items) {
    const seen = new Set();
    return items.filter((it) => {
        const key = (typeof it.label === 'string' ? it.label : it.label.label) + '|' + (it.detail || '');
        if (seen.has(key)) return false;
        seen.add(key); return true;
    });
}

// ---------------------------------------------------------------------------
// diagnostics: cpc --check --stdin
// ---------------------------------------------------------------------------

const running = new Map(); // fsPath -> child process
const foreign = new Map(); // fsPath -> uris of other files we put errors on

function check(doc, diagnostics) {
    if (doc.languageId !== 'cp' || doc.uri.scheme !== 'file') return;
    const file = doc.uri.fsPath;
    const prev = running.get(file);
    if (prev) prev.kill();
    const extra = vscode.workspace.getConfiguration('cp').get('extraArgs') || [];
    const args = [...extra.filter((a) => a !== '--safe'), '--check', '--stdin', file];
    const version = doc.version;
    let child;
    try {
        child = cp.spawn(compilerPath(file), args, { cwd: path.dirname(file) });
    } catch (e) { return; }
    running.set(file, child);
    let err = '';
    child.stderr.on('data', (b) => { err += b; });
    child.stdout.on('data', () => {});
    child.on('error', (e) => {
        running.delete(file);
        if (e.code === 'ENOENT') warnMissing();
    });
    let killed = false;
    child.kill = ((kill) => (...a) => { killed = true; return kill.apply(child, a); })(child.kill);
    const timer = setTimeout(() => child.kill(), 10000);
    child.on('close', (code, signal) => {
        clearTimeout(timer);
        if (running.get(file) === child) running.delete(file);
        if (killed || doc.isClosed || doc.version !== version) return; // superseded
        if (signal) err = `error: cpc crashed (${signal}) while checking this file`;
        for (const u of foreign.get(file) || []) diagnostics.delete(u);
        foreign.set(file, []);
        const mine = [];
        for (const line of err.split('\n')) {
            let m = /^(.*?):(\d+):(\d+): error: (.*)$/.exec(line);
            let target = file, l = 0, c = 0, msg;
            if (m) { target = path.resolve(path.dirname(file), m[1]); l = +m[2] - 1; c = Math.max(0, +m[3] - 1); msg = m[4]; }
            if (target === file && l < doc.lineCount) { // cpc counts bytes; vscode counts utf-16 units
                const bytes = Buffer.from(doc.lineAt(l).text, 'utf8');
                if (bytes.length !== doc.lineAt(l).text.length) c = bytes.subarray(0, c).toString('utf8').length;
            }
            else if ((m = /^error: (.*)$/.exec(line))) msg = m[1];
            else continue;
            const pos = new vscode.Position(l, c);
            let range = new vscode.Range(pos, pos.translate(0, 1));
            if (target === file) {
                const wr = doc.getWordRangeAtPosition(pos);
                if (wr) range = wr;
                else if (l < doc.lineCount) range = new vscode.Range(pos, new vscode.Position(l, doc.lineAt(l).text.length));
                mine.push(new vscode.Diagnostic(range, msg, vscode.DiagnosticSeverity.Error));
            } else {
                const uri = vscode.Uri.file(target);
                diagnostics.set(uri, [new vscode.Diagnostic(range, msg, vscode.DiagnosticSeverity.Error)]);
                foreign.get(file).push(uri);
                // point at the include that brought the error in, if any
                const p = parseDoc(doc);
                const inc = p.includes.find((x) => resolveInclude(x.name, file) === target);
                const il = inc ? inc.line : 0;
                const d = new vscode.Diagnostic(doc.lineAt(il).range, `${path.basename(target)}:${l + 1}:${c + 1}: ${msg}`, vscode.DiagnosticSeverity.Error);
                d.relatedInformation = [new vscode.DiagnosticRelatedInformation(new vscode.Location(uri, range), msg)];
                mine.push(d);
            }
        }
        diagnostics.set(doc.uri, mine);
    });
    child.stdin.on('error', () => {});
    child.stdin.end(doc.getText());
}

let warned = false;
function warnMissing() {
    if (warned) return;
    warned = true;
    vscode.window.showWarningMessage('cp: could not find the compiler (cpc). Set "cp.compilerPath" for diagnostics and running.');
}

// ---------------------------------------------------------------------------
// commands
// ---------------------------------------------------------------------------

function shellQuote(s) { return process.platform === 'win32' ? `"${s}"` : `'${s.replace(/'/g, `'\\''`)}'`; }

async function runFile() {
    const ed = vscode.window.activeTextEditor;
    if (!ed || ed.document.languageId !== 'cp') return;
    await ed.document.save();
    const file = ed.document.uri.fsPath;
    const outDir = path.join(os.tmpdir(), 'cp-run');
    fs.mkdirSync(outDir, { recursive: true });
    const out = path.join(outDir, path.basename(file, '.cp') + (process.platform === 'win32' ? '.exe' : ''));
    const extra = (vscode.workspace.getConfiguration('cp').get('extraArgs') || []).map(shellQuote).join(' ');
    let term = vscode.window.terminals.find((t) => t.name === 'cp run');
    if (!term) term = vscode.window.createTerminal({ name: 'cp run', cwd: path.dirname(file) });
    term.show(true);
    term.sendText(`${shellQuote(compilerPath(file))} ${shellQuote(file)} ${extra} -o ${shellQuote(out)} && ${shellQuote(out)}`);
}

async function showIR() {
    const ed = vscode.window.activeTextEditor;
    if (!ed || ed.document.languageId !== 'cp') return;
    const file = ed.document.uri.fsPath;
    const extra = vscode.workspace.getConfiguration('cp').get('extraArgs') || [];
    const res = cp.spawnSync(compilerPath(file), [...extra, '--emit-ir', '--stdin', file],
        { cwd: path.dirname(file), input: ed.document.getText(), encoding: 'utf8', maxBuffer: 1 << 28 });
    const doc = await vscode.workspace.openTextDocument({ content: (res.stdout || '') + (res.stderr || ''), language: 'plaintext' });
    vscode.window.showTextDocument(doc, vscode.ViewColumn.Beside);
}

// ---------------------------------------------------------------------------

function activate(context) {
    const diagnostics = vscode.languages.createDiagnosticCollection('cp');
    const timers = new Map();
    const schedule = (doc, delay) => {
        if (doc.languageId !== 'cp') return;
        clearTimeout(timers.get(doc.uri.fsPath));
        timers.set(doc.uri.fsPath, setTimeout(() => check(doc, diagnostics), delay));
    };
    const sub = (x) => context.subscriptions.push(x);
    sub(diagnostics);
    sub(vscode.languages.registerDefinitionProvider(selector, providers.definition));
    sub(vscode.languages.registerHoverProvider(selector, providers.hover));
    sub(vscode.languages.registerDocumentSymbolProvider(selector, providers.symbols));
    sub(vscode.languages.registerWorkspaceSymbolProvider(providers.workspaceSymbols));
    sub(vscode.languages.registerCompletionItemProvider(selector, providers.completion, '.', '"'));
    sub(vscode.languages.registerSignatureHelpProvider(selector, providers.signature, '(', ','));
    sub(vscode.languages.registerReferenceProvider(selector, providers.references));
    sub(vscode.commands.registerCommand('cp.run', runFile));
    sub(vscode.commands.registerCommand('cp.showIR', showIR));
    sub(vscode.workspace.onDidOpenTextDocument((d) => schedule(d, 0)));
    sub(vscode.workspace.onDidSaveTextDocument((d) => schedule(d, 0)));
    sub(vscode.workspace.onDidChangeTextDocument((e) => {
        if (vscode.workspace.getConfiguration('cp').get('checkOnType')) schedule(e.document, vscode.workspace.getConfiguration('cp').get('checkDelay'));
    }));
    sub(vscode.workspace.onDidCloseTextDocument((d) => {
        clearTimeout(timers.get(d.uri.fsPath));
        const c = running.get(d.uri.fsPath);
        if (c) c.kill();
        for (const u of foreign.get(d.uri.fsPath) || []) diagnostics.delete(u);
        foreign.delete(d.uri.fsPath);
        diagnostics.delete(d.uri);
        index.delete(d.uri.fsPath); // re-read from disk next time
    }));
    vscode.workspace.textDocuments.forEach((d) => schedule(d, 0));

    // index the workspace in the background (for workspace symbols and
    // definitions in files that aren't included)
    vscode.workspace.findFiles('**/*.cp', '**/{node_modules,build,.git}/**', 5000).then((uris) => {
        for (const u of uris) { try { parsePath(u.fsPath); } catch (e) { /* skip */ } }
    });
    const watcher = vscode.workspace.createFileSystemWatcher('**/*.cp');
    watcher.onDidCreate((u) => parsePath(u.fsPath));
    watcher.onDidChange((u) => parsePath(u.fsPath));
    watcher.onDidDelete((u) => { index.delete(u.fsPath); scopeCache.clear(); });
    sub(watcher);
}

function deactivate() { for (const c of running.values()) c.kill(); }

module.exports = { activate, deactivate, _test: { parseFile, strip, inferInit } };
