#pragma once

#include <vector>
#include <queue>
#include <functional>

#include <thread>
#include <mutex>
#include <condition_variable>
#include <future>


namespace practice {

  class ThreadPool {
  public:
    ThreadPool(std::size_t n_threads) {
      stop = false;
      workers_.reserve(n_threads);

      for (std::size_t i = 0; i < n_threads;++i) {
        workers_.emplace_back(&ThreadPool::worker_loop,this);
      }
    }

    ~ThreadPool() noexcept {
      {
        std::unique_lock lock(mtx_);
        stop = true;
      }
      cv_.notify_all();
      for (auto &w : workers_) {
        w.join();
      }
    }

    template<typename F,typename ...Args>
    auto submit(F&& f, Args&&... args) 
        ->std::future<std::invoke_result_t<F,Args...>>
    {
      using R = std::invoke_result_t<F,Args...>;

      auto task_ptr = std::make_shared<std::packaged_task<R()>>(
        [
          func = std::forward<F>(f),
          tuple_args = std::make_tuple(std::forward<Args>(args)...)
        ]() mutable {
          return std::apply(std::move(func),std::move(tuple_args));
        }
      );

      std::future<R> fut = task_ptr->get_future();

      {
        std::unique_lock lock(mtx_);
        tasks_.emplace([
          task = std::move(task_ptr)
        ]() mutable {
          (*task)();
        });
      }
      cv_.notify_one();
      return fut;
    }


  private:
    std::vector<std::thread> workers_;
    std::queue<std::function<void()>> tasks_;
    std::mutex mtx_;
    std::condition_variable cv_;
    bool stop;


    void worker_loop() {
      while(true) {
        std::function<void()> task;
        {
          std::unique_lock lock(mtx_);
          cv_.wait(lock,[this] {return stop || !tasks_.empty();});
          if (stop && tasks_.empty()) {
            return;
          }
          task = std::move(tasks_.front());
          tasks_.pop();
        }
        task();
      }
    }
  };
}