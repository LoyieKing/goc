// No function: an object with data only, and constants C++ keeps local.
#include "odr.h"
inline long onlyData[4] = {1, 2, 3, 4};
extern const long answers[];
extern const long answers[] = {42, 43};
long *const pointsAt = &onlyData[2];
