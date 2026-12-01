// switch on strings, fallthrough, multiline strings.

char * kind(char * word)
{
    switch (word)                 // char* cases compare by content
    {
        case "add":
        case "sub": return "arithmetic"
        case "jmp": return "control flow"
        default:    return "unknown"
    }
}

int main()
{
    println(kind("add"))
    println(kind("sub"))
    println(kind("jmp"))
    println(kind("nop"))

    // integer switch works like c (with fallthrough and break)
    let x = 2
    switch (x)
    {
        case 1: println("one"); break
        case 2: println("two"); break
        default: println("many")
    }

    let poem = f"roses are red
  violets are blue,
unterminated strings
  would never compile"
    println(poem)

    let roses = starts_with(poem, "roses")
    println(f"len = {len(poem)}, starts with roses = {roses}")
    return 0
}
