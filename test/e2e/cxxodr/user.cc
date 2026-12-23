extern const long answers[];
inline long onlyData[4] = {1, 2, 3, 4};
extern "C" long odr_data() { return answers[1] + onlyData[3]; }
