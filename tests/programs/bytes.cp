// bytes<N>: n raw bytes with value semantics

const KEY = 8

struct entry_t { bytes<KEY> key; int value }

bytes<4> ipv4(int a, int b, int c, int d)
{
    bytes<4> r = {a, b, c, d}
    return r
}

int checksum(bytes<4> b)        // by value: a copy
{
    int s = 0
    for (let x in b) s += x
    b[0] = 0                    // only the copy changes
    return s
}

void fill(bytes<4> & b, byte v) { for (let& x in b) x = v }

template<T> bool same(T a, T b) => a == b

int main()
{
    bytes<4> ip = ipv4(192, 168, 1, 20)
    println(f"{ip[0]}.{ip[1]}.{ip[2]}.{ip[3]}")       // 192.168.1.20: b[i] is a byte
    println(f"{checksum(ip)} {ip[0]}")              // 381 192
    println(f"{sizeof(bytes<4>)} {sizeof(entry_t)}") // 4 16

    bytes<4> copy = ip
    println(f"{copy == ip} {copy != ip}")           // true false
    copy[3] = 21
    println(copy == ip)                              // false
    println(same(copy, ip))                          // false: templates see == too

    bytes<16> name = "bob"                         // zero padded
    println(name)                                    // bob: converts to const char*
    println(f"{len(name)} {name[3]}")              // 3 0

    entry_t e = {"alpha", 1}
    bytes<KEY> k = "alpha"
    println(e.key == k)                              // true
    char * raw = e.key                             // a view of the bytes
    raw[0] = 'A'
    println(e.key)                                   // Alpha
    fill(copy, 7)
    println(f"{copy[0] + copy[3]}")                  // 14
    byte small = 300                               // wraps like any byte: 44
    char letter = 'A'
    println(small, letter, (byte)letter, (char)(small + 21))  // 44 A 65 A
    byte * p = ip                                  // bytes<N> also views as byte*
    println(p[1], max(ip[0], ip[1]))                 // 168 192
    return 0
}
