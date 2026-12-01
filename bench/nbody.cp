// float compute over an array of structs: the classic 5 body simulation
import "math"

struct body { float x; float y; float z; float vx; float vy; float vz; float mass }

body bodies[5]

void init()
{
    let pi = 3.141592653589793
    let solar = 4.0 * pi * pi
    let dpy = 365.24
    body sun = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0, solar}
    body jupiter = {4.84143144246472090e+00, -1.16032004402742839e+00, -1.03622044471123109e-01,
        1.66007664274403694e-03 * dpy, 7.69901118419740425e-03 * dpy, -6.90460016972063023e-05 * dpy,
        9.54791938424326609e-04 * solar}
    body saturn = {8.34336671824457987e+00, 4.12479856412430479e+00, -4.03523417114321381e-01,
        -2.76742510726862411e-03 * dpy, 4.99852801234917238e-03 * dpy, 2.30417297573763929e-05 * dpy,
        2.85885980666130812e-04 * solar}
    body uranus = {1.28943695621391310e+01, -1.51111514016986312e+01, -2.23307578892655734e-01,
        2.96460137564761618e-03 * dpy, 2.37847173959480950e-03 * dpy, -2.96589568540237556e-05 * dpy,
        4.36624404335156298e-05 * solar}
    body neptune = {1.53796971148509165e+01, -2.59193146099879641e+01, 1.79258772950371181e-01,
        2.68067772490389322e-03 * dpy, 1.62824170038242295e-03 * dpy, -9.51592254519715870e-05 * dpy,
        5.15138902046611451e-05 * solar}
    bodies[0] = sun
    bodies[1] = jupiter
    bodies[2] = saturn
    bodies[3] = uranus
    bodies[4] = neptune
    float px = 0.0
    float py = 0.0
    float pz = 0.0
    for (let i = 0; i < 5; i++)
    {
        px += bodies[i].vx * bodies[i].mass
        py += bodies[i].vy * bodies[i].mass
        pz += bodies[i].vz * bodies[i].mass
    }
    bodies[0].vx = -px / solar
    bodies[0].vy = -py / solar
    bodies[0].vz = -pz / solar
}

void advance(float dt)
{
    for (let i = 0; i < 5; i++)
    {
        let b = &bodies[i]
        for (let j = i + 1; j < 5; j++)
        {
            let c = &bodies[j]
            let dx = b->x - c->x
            let dy = b->y - c->y
            let dz = b->z - c->z
            let d2 = dx * dx + dy * dy + dz * dz
            let mag = dt / (d2 * math.sqrt(d2))
            b->vx -= dx * c->mass * mag
            b->vy -= dy * c->mass * mag
            b->vz -= dz * c->mass * mag
            c->vx += dx * b->mass * mag
            c->vy += dy * b->mass * mag
            c->vz += dz * b->mass * mag
        }
    }
    for (let i = 0; i < 5; i++)
    {
        let b = &bodies[i]
        b->x += dt * b->vx
        b->y += dt * b->vy
        b->z += dt * b->vz
    }
}

float energy()
{
    float e = 0.0
    for (let i = 0; i < 5; i++)
    {
        let b = &bodies[i]
        e += 0.5 * b->mass * (b->vx * b->vx + b->vy * b->vy + b->vz * b->vz)
        for (let j = i + 1; j < 5; j++)
        {
            let c = &bodies[j]
            let dx = b->x - c->x
            let dy = b->y - c->y
            let dz = b->z - c->z
            e -= b->mass * c->mass / math.sqrt(dx * dx + dy * dy + dz * dz)
        }
    }
    return e
}

int main()
{
    init()
    println((int)(energy() * 1000000000.0))
    for (let i = 0; i < 15000000; i++) advance(0.01)
    println((int)(energy() * 1000000000.0))
    return 0
}
