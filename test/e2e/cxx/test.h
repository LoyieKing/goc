#pragma once
// In a function that returns 0 or the line that failed.
#define CHECK(c)                                                               \
  do {                                                                         \
    if (!(c))                                                                  \
      return __LINE__;                                                         \
  } while (0)
