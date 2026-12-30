extern "C" {
void trace_step(unsigned step);

int seed_value = 31;
thread_local int seed_tls = 23;

int increment_seed() {
    return ++seed_tls;
}
}

[[gnu::constructor]] static void initialize_seed() {
    trace_step(seed_tls == 23 ? 1 : 0);
}

[[gnu::destructor]] static void finalize_seed() {
    trace_step(7);
}
