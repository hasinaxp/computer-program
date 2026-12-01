int main() {
    print("a", 1)
    print(2)
    println()
    println("x =", 3)
    let r = system("echo from sh; exit 3")
    println(f"code {r}")
    println(system("kill -9 $$"))
}
