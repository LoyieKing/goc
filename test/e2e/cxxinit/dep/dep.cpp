// Constant-initialised: ready before any constructor runs.
static long logged[64];
static long count;

extern "C" void dep_note(long id) { logged[count++] = id; }
extern "C" long *dep_log(long *n) {
  *n = count;
  return logged;
}

struct Answer {
  long v;
  Answer() : v(42) { dep_note(1); }
  ~Answer() { v = 0; }
};
static Answer answer;
extern "C" long dep_answer() { return answer.v; }
