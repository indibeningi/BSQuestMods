#pragma once
// Compile out the entire expression, including formatting and argument evaluation.
#ifndef FAST_VERBOSE_LOGS
#define FAST_VERBOSE_LOGS 0
#endif
#if FAST_VERBOSE_LOGS
#define FAST_DETAIL_LOG(...) __VA_ARGS__
#else
#define FAST_DETAIL_LOG(...) ((void)0)
#endif
