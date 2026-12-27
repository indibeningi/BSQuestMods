#pragma once
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <thread>
#include <stdexcept>
namespace qmc {
// Durable commands run in submission order, independently of Unity frames.
class SerialExecutor {
    std::mutex mutex;std::condition_variable changed;
    std::deque<std::packaged_task<void()>> queue;bool stopped=false;
    std::thread worker;
public:
    SerialExecutor():worker([this]{
        for(;;){
            std::packaged_task<void()> task;
            {std::unique_lock lock(mutex);changed.wait(lock,[&]{return stopped||!queue.empty();});
             if(queue.empty())return;task=std::move(queue.front());queue.pop_front();}
            task();
        }
    }){}
    std::future<void> post(std::function<void()> action){
        std::packaged_task<void()> task(std::move(action));auto result=task.get_future();
        {std::lock_guard lock(mutex);if(stopped)throw std::runtime_error("Control queue stopped");queue.push_back(std::move(task));}
        changed.notify_one();return result;
    }
    ~SerialExecutor(){
        {std::lock_guard lock(mutex);stopped=true;}
        changed.notify_one();worker.join();
    }
};
}
