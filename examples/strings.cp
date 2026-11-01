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
    print(kind("add"))
    print(kind("sub"))
    print(kind("jmp"))
    print(kind("nop"))

    // integer switch works like c (with fallthrough and break)
    let x = 2
    switch (x)
    {
        case 1: print("one"); break
        case 2: print("two"); break
        default: print("many")
    }

    let poem = """roses are red
  violets are blue,
unterminated strings
  would never compile"""
    print(poem)

    let roses = starts_with(poem, "roses")
    print(f"len = {len(poem)}, starts with roses = {roses}")
    return 0
}
