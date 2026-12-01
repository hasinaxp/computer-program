// regex: python's re syntax, checked against python
import "regex"

void show(const char * pat, const char * s)
{
    let m = regex.compile(pat).search(s)
    if (!m) { println(f"{pat} | {s} -> none"); return }
    putstr(f"{pat} | {s} -> {m.start()}..{m.end()} {m}")
    for (let g in 1..m.count) putstr(f" [{m.start(g)},{m.end(g)}]")
    println("")
}

int main()
{
    show("(\\w+)@(\\w+)\\.com", "mail bob@example.com today")
    show("a|ab", "xab")
    show("(a|ab)(c|bcd)(d*)", "abcd")
    show("<.+?>", "<a><b>")
    show("<.+>", "<a><b>")
    show("a{2,3}", "aaaa")
    show("a{2,3}?", "aaaa")
    show("x{2}y{1,}", "xxxyy")
    show("[^a-c]+", "abcdefabc")
    show("[\\d.]+", "pi is 3.14!")
    show("[a\\-z]+", "b-az")
    show("^\\s*(\\S+)\\s*$", "   word  ")
    show("\\bfox\\b", "foxes fox")
    show("\\Bo\\B", "on top")
    show("(?i)HELLO (w)orld", "say hello World")
    show("(a)|(b)", "b")
    show("(?:ab)+c", "ababc")
    show("a{,2}", "a{,2}")
    show("", "abc")
    show("$", "abc")
    show("(a+)+$", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab")   // python takes forever here
    show("colou?r", "the color")
    show("\\t\\n", "a\t\nb")

    let num = regex.compile("-?\\d+")
    println(num.find_all("x=10, y=-3, z=42"), num.count("1 2 3 4"))
    println(num.full("-12"), num.full("-12a"), regex.compile("a|ab").full("ab"))
    println(regex.replace("(\\w+)=(\\w+)", "a=1 b=2", "\\2=\\1"), regex.replace("x*", "abc", "-"))
    println(regex.compile("[,;]\\s*").split("a, b;c,  d"), regex.compile("\\s+").split(" lead"))
    for (let m in regex.compile("\\b\\w").matches("the quick fox")) println(m.start(), m)
    println(regex.is_valid("a(b"), regex.is_valid("[a-"), regex.is_valid("*a"), regex.is_valid("(a)[b]{1,2}?"))
    println(regex.test("^\\d{3}-\\d{4}$", "555-1234"), regex.test("^\\d{3}-\\d{4}$", "555-12345"))
    regex.compile("a(b")
    return 0
}
