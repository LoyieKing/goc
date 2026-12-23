/* Every test returns 0, or the line of the check that failed. */
#define CHECK(c) do { if (!(c)) return __LINE__; } while (0)
