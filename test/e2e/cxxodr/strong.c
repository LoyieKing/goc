/* The strong definitions of what package lib defines weakly. */
long weak_hook(void) { return 2; }
long weak_tunable = 20;
__attribute__((weak)) long weak_both(void) { return 7; }
long weak_present(long x) { return x * x; }

long main_hook(void) { return weak_hook(); }
void *main_both(void) { return (void *)weak_both; }
