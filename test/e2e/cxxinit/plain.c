/* Constructor functions in C, with and without a priority. */
void dep_note(long id);
__attribute__((constructor(150))) static void c_early(void) { dep_note(10); }
__attribute__((constructor)) static void c_plain(void) { dep_note(25); }
