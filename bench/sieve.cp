// byte array traffic: sieve of eratosthenes
int main()
{
    let n = 20000000
    let s = alloc(n + 1)
    let count = 0
    for (let rep = 0; rep < 5; rep++)
    {
        for (let i = 0; i <= n; i++) s[i] = 1
        s[0] = 0
        s[1] = 0
        for (let i = 2; i * i <= n; i++)
            if (s[i])
                for (let j = i * i; j <= n; j += i) s[j] = 0
        count = 0
        for (let i = 0; i <= n; i++) if (s[i]) count++
    }
    println(count)
    return 0
}
