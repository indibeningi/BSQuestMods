#pragma once
#include <android/log.h>
// adb logcat -s QuestBroadcast
#define LOG_INFO(...) __android_log_print(ANDROID_LOG_INFO, "QuestBroadcast", __VA_ARGS__)
#define LOG_ERROR(...) __android_log_print(ANDROID_LOG_ERROR, "QuestBroadcast", __VA_ARGS__)
