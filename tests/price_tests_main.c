/* price-app's C tests: one executable, a suite an area, selected by CMake's "<suite>.*" pattern. */
#include "dd_test.h"

extern const dd_test_suite pa_market_suite;
extern const dd_test_suite pa_network_suite;
extern const dd_test_suite pa_binance_suite;

int main(int argc, char** argv)
{
	static const dd_test_suite* const suites[] = {&pa_market_suite, &pa_network_suite, &pa_binance_suite};
	return dd_test_main(argc, argv, suites, sizeof suites / sizeof suites[0]);
}

/* The crash handlers, which need the system's headers. */
#define DD_TEST_MAIN 1
#include "dd_test.h"
