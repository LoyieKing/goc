#include "init.h"

static long sum = table[0].v + table[1].v + table[2].v;
static Noted c(30);
extern "C" long init_sum() { return sum; }
extern "C" long init_once() { return once.id + Tmpl<24>::member.id; }
__attribute__((init_priority(250))) static Noted between(13);
