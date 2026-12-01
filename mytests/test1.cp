
struct map {
    int width
    int height
    int * data
}

void _on_destroy(map & m) { free(m.data) }


map create_map(int w, int h)  => map{
        .width = w,
        .height = h,
        .data = (int*)alloc(sizeof(int) * w * h)
}

int & at(map & m, int x, int y) => m.data[y * m.width + x]


int main() {
    map m = create_map(10, 10)
    for (let y = 0; y < m.height; y++) {
        for (let x = 0; x < m.width; x++) {
            m.at(x, y) = 2
        }
    }

    while(true) {
        system("clear")
        for (let y = 0; y < m.height; y++) {
            for (let x = 0; x < m.width; x++) {
                print(m.at(x, y))
            }
            print("\n")
        }
        sleep_ms(200)
    }

}