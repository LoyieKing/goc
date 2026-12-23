// GoogleTest without death tests: they fork, and a Go program cannot. The
// statements in EXPECT_DEATH and its relatives are compiled but not run.
#include <gtest/internal/gtest-port.h>
#undef GTEST_HAS_DEATH_TEST
#include <gtest/gtest-death-test.h>

#define EXPECT_DEATH EXPECT_DEATH_IF_SUPPORTED
#define ASSERT_DEATH ASSERT_DEATH_IF_SUPPORTED
#ifdef NDEBUG
#define EXPECT_DEBUG_DEATH(statement, regex) GTEST_EXECUTE_STATEMENT_(statement, regex)
#else
#define EXPECT_DEBUG_DEATH EXPECT_DEATH_IF_SUPPORTED
#endif
#define ASSERT_DEBUG_DEATH EXPECT_DEBUG_DEATH
#define EXPECT_EXIT(statement, predicate, regex) EXPECT_DEATH_IF_SUPPORTED(statement, regex)
