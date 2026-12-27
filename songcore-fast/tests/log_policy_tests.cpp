#include "FastLogPolicy.hpp"
#include <iostream>
int main() {
    int calls = 0;
    FAST_DETAIL_LOG(++calls);
#if FAST_VERBOSE_LOGS
    if (calls != 1) return 1;
#else
    // Disabled logs must neither evaluate arguments nor require logger types.
    FAST_DETAIL_LOG(a_logger_that_does_not_exist(expensive_argument_that_does_not_exist()));
    if (calls != 0) return 1;
#endif
    std::cout << "Diagnostic logging policy passed (enabled=" << FAST_VERBOSE_LOGS << ")\n";
}
