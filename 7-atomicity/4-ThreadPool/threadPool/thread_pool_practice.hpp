#pragma once

#include <thread>
#include <mutex>
#include <future>
#include <condition_variable>

#include <vector>
#include <queue>
#include <functional>

namespace practice {
  
  class ThreadPool {
  public:
    explicit ThreadPool(std::size_t n_threads) : stopping{false} {
      if (n_threads == 0) {
        throw std::runtime_error("At least 1 thread is required for a pool");
      }
      workers.reserve(n_threads);

      for (std::size_t i = 0; i < n_threads;++i) {
        workers.emplace_back(&ThreadPool::worker_loop,this);
      }
    }

    ~ThreadPool() noexcept {
      {
        std::unique_lock lock(mtx);
        stopping = true;
      }
      cv.notify_all();
      for (auto &worker_thread : workers) {
        worker_thread.join();
      }
    }


    template<typename F, typename ...Args>
    auto submit(F&& f, Args&& ... args) 
    ->std::future<std::invoke_result_t<F,Args ...>> 
    {
      using R = std::invoke_result_t<F,Args ...>;

      auto task_ptr = std::make_shared<std::packaged_task<R()>>(
        [
          func = std::forward<F>(f),
          tuple_arguments = std::make_tuple(std::forward<Args>(args)...)
        ]() mutable {
          return std::apply(std::move(func),std::move(tuple_arguments));
        }
      );

      std::future<R> fut = task_ptr->get_future();

      {
        std::unique_lock lock(mtx);
        tasks.emplace(
          [
            task = std::move(task_ptr)
          ] () mutable {
            (*task)();
          }
        );
      }

      cv.notify_one();

      return fut;
    }






  private:
    bool stopping;
    std::vector<std::thread> workers;
    std::queue<std::function<void()>> tasks;
    mutable std::mutex mtx;
    std::condition_variable cv;

    void worker_loop() {
      while(true) {
        std::function<void()> task;
        {
          std::unique_lock lock(mtx);
          cv.wait(lock,[this] {return stopping || !tasks.empty();});
          if (stopping && tasks.empty()) {
            return;
          }
          task = std::move(tasks.front());
          tasks.pop();
        }
        task();
      }

    }



  };
}

// int main() {

// }