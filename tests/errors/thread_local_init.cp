// expect: a thread_local starts zeroed in every thread
thread_local int hits = 5
int main() { return hits }
