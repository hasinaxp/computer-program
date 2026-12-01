// bit twiddling: sha-256 over 64 MiB of generated data, then 200k chained hashes of the digest
uint32 K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2 }

uint rotr(uint x, uint n) => ((x >> n) | (x << (32u - n))) & 0xffffffffu

void block(uint32 * h, byte * p)
{
    uint w[64]
    for (let i = 0; i < 16; i++)
        w[i] = ((uint)p[i * 4] << 24u) | ((uint)p[i * 4 + 1] << 16u) | ((uint)p[i * 4 + 2] << 8u) | (uint)p[i * 4 + 3]
    for (let i = 16; i < 64; i++)
    {
        let s0 = rotr(w[i - 15], 7u) ^ rotr(w[i - 15], 18u) ^ (w[i - 15] >> 3u)
        let s1 = rotr(w[i - 2], 17u) ^ rotr(w[i - 2], 19u) ^ (w[i - 2] >> 10u)
        w[i] = (w[i - 16] + s0 + w[i - 7] + s1) & 0xffffffffu
    }
    uint a = h[0]
    uint b = h[1]
    uint c = h[2]
    uint d = h[3]
    uint e = h[4]
    uint f = h[5]
    uint g = h[6]
    uint hh = h[7]
    for (let i = 0; i < 64; i++)
    {
        let s1 = rotr(e, 6u) ^ rotr(e, 11u) ^ rotr(e, 25u)
        let ch = (e & f) ^ (~e & g)
        let t1 = (hh + s1 + ch + (uint)K[i] + w[i]) & 0xffffffffu
        let s0 = rotr(a, 2u) ^ rotr(a, 13u) ^ rotr(a, 22u)
        let maj = (a & b) ^ (a & c) ^ (b & c)
        let t2 = (s0 + maj) & 0xffffffffu
        hh = g
        g = f
        f = e
        e = (d + t1) & 0xffffffffu
        d = c
        c = b
        b = a
        a = (t1 + t2) & 0xffffffffu
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh
}

// digest of n bytes at p into out (32 bytes)
void sha256(byte * p, int n, byte * out)
{
    uint32 h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19}
    let full = n / 64
    for (let i = 0; i < full; i++) block(h, p + i * 64)
    byte tail[128]
    let rest = n - full * 64
    for (let i = 0; i < rest; i++) tail[i] = p[full * 64 + i]
    tail[rest] = 0x80
    let tlen = rest + 9 <= 64 ? 64 : 128
    for (let i = rest + 1; i < tlen; i++) tail[i] = 0
    let bits = (uint)n * 8u
    for (let i = 0; i < 8; i++) tail[tlen - 1 - i] = (byte)(bits >> (uint)(i * 8))
    block(h, tail)
    if (tlen == 128) block(h, tail + 64)
    for (let i = 0; i < 8; i++)
        for (let j = 0; j < 4; j++) out[i * 4 + j] = (byte)((uint)h[i] >> (uint)(24 - j * 8))
}

int main()
{
    let n = 64 * 1024 * 1024 + 13
    let data = byte[n]
    uint x = 12345u
    for (let i = 0; i < n; i++)
    {
        x = x * 1103515245u + 12345u
        data[i] = (byte)(x >> 16u)
    }
    byte d[32]
    sha256(data, n, d)
    for (let i = 0; i < 200000; i++) sha256(d, 32, d)
    let digits = "0123456789abcdef"
    char text[65]
    for (let i = 0; i < 32; i++)
    {
        text[i * 2] = digits[d[i] >> 4]
        text[i * 2 + 1] = digits[d[i] & 15]
    }
    text[64] = (char)0
    println(text)
    return 0
}
