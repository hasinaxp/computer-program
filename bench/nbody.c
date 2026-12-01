#include <stdio.h>
#include <math.h>
typedef struct { double x, y, z, vx, vy, vz, mass; } body;
static body bodies[5];
static void init(void)
{
    double pi = 3.141592653589793, solar = 4.0 * pi * pi, dpy = 365.24;
    body sun = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0, solar};
    body jupiter = {4.84143144246472090e+00, -1.16032004402742839e+00, -1.03622044471123109e-01,
        1.66007664274403694e-03 * dpy, 7.69901118419740425e-03 * dpy, -6.90460016972063023e-05 * dpy,
        9.54791938424326609e-04 * solar};
    body saturn = {8.34336671824457987e+00, 4.12479856412430479e+00, -4.03523417114321381e-01,
        -2.76742510726862411e-03 * dpy, 4.99852801234917238e-03 * dpy, 2.30417297573763929e-05 * dpy,
        2.85885980666130812e-04 * solar};
    body uranus = {1.28943695621391310e+01, -1.51111514016986312e+01, -2.23307578892655734e-01,
        2.96460137564761618e-03 * dpy, 2.37847173959480950e-03 * dpy, -2.96589568540237556e-05 * dpy,
        4.36624404335156298e-05 * solar};
    body neptune = {1.53796971148509165e+01, -2.59193146099879641e+01, 1.79258772950371181e-01,
        2.68067772490389322e-03 * dpy, 1.62824170038242295e-03 * dpy, -9.51592254519715870e-05 * dpy,
        5.15138902046611451e-05 * solar};
    bodies[0] = sun; bodies[1] = jupiter; bodies[2] = saturn; bodies[3] = uranus; bodies[4] = neptune;
    double px = 0.0, py = 0.0, pz = 0.0;
    for (int i = 0; i < 5; i++)
    {
        px += bodies[i].vx * bodies[i].mass;
        py += bodies[i].vy * bodies[i].mass;
        pz += bodies[i].vz * bodies[i].mass;
    }
    bodies[0].vx = -px / solar; bodies[0].vy = -py / solar; bodies[0].vz = -pz / solar;
}
static void advance(double dt)
{
    for (int i = 0; i < 5; i++)
    {
        body * b = &bodies[i];
        for (int j = i + 1; j < 5; j++)
        {
            body * c = &bodies[j];
            double dx = b->x - c->x, dy = b->y - c->y, dz = b->z - c->z;
            double d2 = dx * dx + dy * dy + dz * dz;
            double mag = dt / (d2 * sqrt(d2));
            b->vx -= dx * c->mass * mag; b->vy -= dy * c->mass * mag; b->vz -= dz * c->mass * mag;
            c->vx += dx * b->mass * mag; c->vy += dy * b->mass * mag; c->vz += dz * b->mass * mag;
        }
    }
    for (int i = 0; i < 5; i++)
    {
        body * b = &bodies[i];
        b->x += dt * b->vx; b->y += dt * b->vy; b->z += dt * b->vz;
    }
}
static double energy(void)
{
    double e = 0.0;
    for (int i = 0; i < 5; i++)
    {
        body * b = &bodies[i];
        e += 0.5 * b->mass * (b->vx * b->vx + b->vy * b->vy + b->vz * b->vz);
        for (int j = i + 1; j < 5; j++)
        {
            body * c = &bodies[j];
            double dx = b->x - c->x, dy = b->y - c->y, dz = b->z - c->z;
            e -= b->mass * c->mass / sqrt(dx * dx + dy * dy + dz * dz);
        }
    }
    return e;
}
int main(void)
{
    init();
    printf("%ld\n", (long)(energy() * 1000000000.0));
    for (long i = 0; i < 15000000; i++) advance(0.01);
    printf("%ld\n", (long)(energy() * 1000000000.0));
    return 0;
}
