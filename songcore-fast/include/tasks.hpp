#pragma once

#include "beatsaber-hook/shared/utils/il2cpp-utils.hpp"
#include "System/Threading/Tasks/Task_1.hpp"
#include "System/Threading/CancellationTokenSource.hpp"
#include "System/Exception.hpp"
#include "Utils/TaskCompletion.hpp"
#include <memory>
#include <thread>

namespace SongCore {
    template<typename T>
    using Task = System::Threading::Tasks::Task_1<T>;
    using System::Threading::CancellationToken;

    // Native closures are not managed GC roots. Pin their references before
    // starting the worker, including requests cancelled before it gets CPU time.
    template<class T>
    auto RootTaskObject(T* object) {
        const auto handle = object ? il2cpp_functions::gchandle_new(reinterpret_cast<Il2CppObject*>(object), false) : 0;
        return std::shared_ptr<decltype(handle)>(new decltype(handle)(handle), [](auto* value) {
            if (*value) il2cpp_functions::gchandle_free(*value);
            delete value;
        });
    }

    template<typename Ret, typename T>
    requires(!std::is_same_v<Ret, void> && std::is_invocable_r_v<Ret, T>)
    static Task<Ret>* StartTask(T&& func) {
        auto task = Task<Ret>::New_ctor();
        auto taskRoot = RootTaskObject(task);
        il2cpp_utils::il2cpp_aware_thread([task, taskRoot, work = std::forward<T>(func)]() mutable {
            Utils::CompleteTask(std::move(work), [] { return false; },
                [task](auto result) { task->TrySetResult(result); }, [] {},
                [task](const char* message) { task->TrySetException(System::Exception::New_ctor(message)); });
        }).detach();
        return task;
    }

    template<typename Ret, typename T>
    requires(!std::is_same_v<Ret, void> && std::is_invocable_r_v<Ret, T, CancellationToken>)
    static Task<Ret>* StartTask(T&& func, CancellationToken&& cancelToken) {
        if (cancelToken.IsCancellationRequested) return Task<Ret>::template FromCanceled<Ret>(cancelToken);
        auto task = Task<Ret>::New_ctor();
        auto taskRoot = RootTaskObject(task);
        auto cancellationRoot = RootTaskObject(cancelToken._source);
        il2cpp_utils::il2cpp_aware_thread([task, taskRoot, cancellationRoot, cancelToken, work = std::forward<T>(func)]() mutable {
            Utils::CompleteTask([&] { return std::invoke(work, cancelToken); },
                [&] { return cancelToken.IsCancellationRequested; },
                [task](auto result) { task->TrySetResult(result); },
                [&] { task->TrySetCanceled(cancelToken); },
                [task](const char* message) { task->TrySetException(System::Exception::New_ctor(message)); });
        }).detach();
        return task;
    }
}
