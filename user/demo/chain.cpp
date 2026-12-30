extern "C" {
void trace_step(unsigned step);
int increment_seed();
extern int seed_value;
int *seed_pointer = &seed_value;
thread_local int chain_tls = 8;

int combine(int input) {
    return input + *seed_pointer + increment_seed() + ++chain_tls;
}
}

[[gnu::constructor]] static void initialize_chain() {
    trace_step(*seed_pointer == 31 && chain_tls == 8 ? 2 : 0);
}

[[gnu::destructor]] static void finalize_chain() {
    trace_step(6);
}
