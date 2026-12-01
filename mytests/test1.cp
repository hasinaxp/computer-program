// a spinning ascii donut: a torus turned about two axes, lit from above-behind
import "math"

define W 80
define H 24
define N 1920                         // W * H cells

int main() {
    float a = 0.0                       // turn about the x axis
    float b = 0.0                       // turn about the z axis
    char screen[N]
    float depth[N]                      // 1/z per cell: the nearest point wins
    const char * shades = ".,-~:;=!*#$@"

    write("\x1b[2J")                    // clear the terminal once
    for (let frame = 0; frame < 2000; frame++) {
        for (let i = 0; i < N; i++) { screen[i] = ' '; depth[i] = 0.0 }
        float ca = math.cos(a), sa = math.sin(a)
        float cb = math.cos(b), sb = math.sin(b)

        // theta goes around the tube, phi around the donut's center
        for (float theta = 0.0; theta < math.TAU; theta += 0.07) {
            float ct = math.cos(theta), st = math.sin(theta)
            for (float phi = 0.0; phi < math.TAU; phi += 0.02) {
                float cp = math.cos(phi), sp = math.sin(phi)
                float cx = 2.0 + ct                         // circle of radius 1, 2 out from the axis
                float cy = st
                float x = cx * (cb * cp + sa * sb * sp) - cy * ca * sb
                float y = cx * (sb * cp - sa * cb * sp) + cy * ca * cb
                float ooz = 1.0 / (5.0 + ca * cx * sp + cy * sa)  // 1/z, the donut 5 away
                int col = (int)(W / 2 + 30.0 * ooz * x)
                int row = (int)(H / 2 - 15.0 * ooz * y)
                if (col < 0 || col >= W || row < 0 || row >= H) continue
                // the surface normal dotted with the light direction (0, 1, -1)
                float lum = cp * ct * sb - ca * ct * sp - sa * st + cb * (ca * st - ct * sa * sp)
                int k = row * W + col
                if (ooz > depth[k]) {
                    depth[k] = ooz
                    int shade = (int)(lum * 8.0)
                    screen[k] = shades[shade > 0 ? (shade > 11 ? 11 : shade) : 0]
                }
            }
        }

        write("\x1b[H")                 // back to the top left: draw over the last frame
        for (let r = 0; r < H; r++) {
            write(&screen[r * W], W)
            write("\n")
        }
        flush()
        a += 0.04
        b += 0.02
        sleep_ms(16)
    }
}
