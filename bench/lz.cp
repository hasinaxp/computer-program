// compression: an lz77 style compressor (hash table match finder) and decompressor over 24 MiB of text
uint seed = 5u

int next_rand()
{
    seed = seed * 6364136223846793005u + 1442695040888963407u
    return (int)(seed >> 33u)
}

int read32(byte * p) => (int)p[0] | ((int)p[1] << 8) | ((int)p[2] << 16) | ((int)p[3] << 24)

// tokens: 0 <byte> is a literal, 1 <len> <off0> <off1> <off2> copies len bytes from off bytes back
int compress(byte * src, int n, byte * out, int * table)
{
    for (let i = 0; i < 65536; i++) table[i] = 0
    let i = 0
    let o = 0
    while (i + 4 <= n)
    {
        let h = ((read32(src + i) * 2654435761) & 0xffffffff) >> 16
        let cand = table[h] - 1
        table[h] = i + 1
        if (cand >= 0 && i - cand < (1 << 24) && read32(src + cand) == read32(src + i))
        {
            let len = 4
            while (i + len < n && len < 255 && src[cand + len] == src[i + len]) len++
            let off = i - cand
            out[o] = 1
            out[o + 1] = (byte)len
            out[o + 2] = (byte)off
            out[o + 3] = (byte)(off >> 8)
            out[o + 4] = (byte)(off >> 16)
            o += 5
            i += len
        }
        else
        {
            out[o] = 0
            out[o + 1] = src[i]
            o += 2
            i++
        }
    }
    while (i < n) { out[o] = 0; out[o + 1] = src[i]; o += 2; i++ }
    return o
}

int decompress(byte * src, int n, byte * out)
{
    let i = 0
    let o = 0
    while (i < n)
    {
        if (src[i] == 0) { out[o] = src[i + 1]; o++; i += 2; continue }
        let len = (int)src[i + 1]
        let off = (int)src[i + 2] | ((int)src[i + 3] << 8) | ((int)src[i + 4] << 16)
        for (let k = 0; k < len; k++) out[o + k] = out[o - off + k]    // may overlap: byte by byte
        o += len
        i += 5
    }
    return o
}

int main()
{
    // text from a 512 word vocabulary
    let vocab = char[512 * 12]
    for (let w = 0; w < 512; w++)
    {
        let l = 2 + next_rand() % 9
        for (let k = 0; k < l; k++) vocab[w * 12 + k] = (char)('a' + next_rand() % 26)
    }
    let n = 24 * 1024 * 1024
    let text = byte[n]
    let p = 0
    while (p < n)
    {
        let w = next_rand() % (1 + next_rand() % 512)
        for (let k = 0; vocab[w * 12 + k] != 0 && p < n; k++) { text[p] = (byte)vocab[w * 12 + k]; p++ }
        if (p < n) { text[p] = next_rand() % 13 == 0 ? (byte)'\n' : (byte)' '; p++ }
    }
    let packed = byte[n * 2 + 16]
    let back = byte[n]
    let table = int[65536]
    let size = 0
    let ok = 0
    for (let rep = 0; rep < 3; rep++)
    {
        size = compress(text, n, packed, table)
        let m = decompress(packed, size, back)
        if (m == n && mem_eq(text, back, n)) ok++
    }
    uint sum = 0u
    for (let i = 0; i < size; i++) sum = sum * 131u + (uint)packed[i]
    println(f"{n} {size} {ok} {sum % 1000000007u}")
    return 0
}
