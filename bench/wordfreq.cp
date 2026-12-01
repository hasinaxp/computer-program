// text processing with the library: generate 3M words, count them in a ds.hashmap, rank with ds.vector.sort
import "ds"

struct entry { char * word; int count }

uint seed = 1u

int next_rand()
{
    seed = seed * 6364136223846793005u + 1442695040888963407u
    return (int)(seed >> 33u)
}

bool before(entry a, entry b)
{
    if (a.count != b.count) return a.count > b.count
    let i = 0
    while (a.word[i] != 0 && a.word[i] == b.word[i]) i++
    return a.word[i] < b.word[i]
}

int main()
{
    let words = 5000000
    let text = char[words * 16]
    let p = 0
    for (let i = 0; i < words; i++)
    {
        let id = next_rand() % (1 + next_rand() % 80000)    // skewed: small ids are common
        let x = id
        while (true)
        {
            text[p] = (char)('a' + x % 26)
            p++
            x /= 26
            if (x == 0) break
        }
        text[p] = (char)('a' + id * 7 % 26)
        text[p + 1] = ' '
        p += 2
    }

    let counts = ds.hashmap<char *, int>{}
    let start = 0
    for (let i = 0; i < p; i++)
        if (text[i] == ' ')
        {
            text[i] = (char)0
            counts[text + start] += 1
            start = i + 1
        }

    let ranked = ds.vector<entry>{}
    for (let k in counts)
    {
        entry e = {k, counts[k]}
        ranked.push(e)
    }
    ranked.sort(before)

    let check = 0
    for (let i = 0; i < ranked.count; i++) check = (check + (i + 1) * ranked[i].count * len(ranked[i].word)) % 1000000007
    println(f"{ranked.count} {ranked[0].word}:{ranked[0].count} {ranked[1].word}:{ranked[1].count} {ranked[2].word}:{ranked[2].count} {check}")
    return 0
}
