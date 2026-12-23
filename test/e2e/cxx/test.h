#pragma once
// In a function that returns 0 or the line that failed.
#define CHECK(c)                                                               \
  do {                                                                         \
    if (!(c))                                                                  \
      return __LINE__;                                                         \
  } while (0)
struct MoreTest {
  const char *name;
  long (*fn)(long);
};
extern const MoreTest moreTests[]; // more.cc; ends with a null name
