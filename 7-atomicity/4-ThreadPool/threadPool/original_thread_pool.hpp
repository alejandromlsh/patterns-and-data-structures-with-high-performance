#pragma once
#include <condition_variable>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <queue>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <vector>

// hay varios niveles de lambdas para permitir la maxima flexibilidad al thread pool

// worker thread llama a un task de std::function<void()>
// este task es el lambda de la line: tasks_.emplace([task = std::move(task)] { (*task)(); });

// ese lambda invoca al operador() del packaged_task

// que invoca al lambda:             [func  = std::forward<F>(f),
            //  targs = std::make_tuple(std::forward<Args>(args)...)]() mutable {
            //     return std::apply(std::move(func), std::move(targs));
// y finalmente ejecuta la tarea 

// este sistem de varias capas garantiza que podamos pasarle al ThreadPool una tarea
// de cualquier tipo, con cualquier return type y cualquier numero de argumentos 
// y ademas obtener un future con el que extraer valores de esa tarea

class ThreadPool {
public:
  explicit ThreadPool(std::size_t n_threads) : stop_(false){
    if (n_threads == 0)
        throw std::invalid_argument("ThreadPool requires at least 1 thread");

    workers_.reserve(n_threads);
    for (std::size_t i = 0; i < n_threads; ++i) {
        workers_.emplace_back([this] { worker_loop(); });
        // workers_.emplace_back(&worker_loop,this); also possible

    }
  }

    ~ThreadPool() {
        {
            std::unique_lock lock(mu_);
            stop_ = true;
        }
        cv_.notify_all();
        for (auto& t : workers_) t.join();
    }

    // Non-copyable, non-movable
    ThreadPool(const ThreadPool&)            = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    // Submit a callable; returns std::future<ReturnType>
    template <typename F, typename... Args>
    auto submit(F&& f, Args&&... args)
        -> std::future<std::invoke_result_t<F, Args...>>
    {
        using R = std::invoke_result_t<F, Args...>;



      // first created the packaged_task with the function to excute 
      // and the shared pointer owning it
      // We create a no-arg lambda that calls f(args...) and returns its result.
      // This allows submit to accept any callable F with arbitrary Args... and still produce a std::packaged_task<R()>.
      // tuple is necessary because capture list is not variadic
      // std::apply unpacks the tuple and calls func(args...). Basicamente aplica los argumentos al callable
        auto task = std::make_shared<std::packaged_task<R()>>(
            [func  = std::forward<F>(f),
             targs = std::make_tuple(std::forward<Args>(args)...)]() mutable {
                return std::apply(std::move(func), std::move(targs));
            });

        std::future<R> fut = task->get_future();

        {
          std::unique_lock lock(mu_);
          if (stop_)
              throw std::runtime_error("submit on stopped ThreadPool");
          // append a lambda that executes the packaged task to the tasks queue
          // This lambda adapts the specific std::packaged_task<R()> to the generic std::function<void()> interface of the queue
          // compilaria y funcionaria igual sin std::move() ya que es shared ptr
          tasks_.emplace([task = std::move(task)] { 
            // (*task)(); 
            // equivalente a hacer
            std::packaged_task<R()>& ref = *task;
            ref();
          
          });
        }
        cv_.notify_one();
        return fut;
    }

    std::size_t size()     const noexcept { return workers_.size(); }
    std::size_t pending()  const noexcept {
        std::unique_lock lock(mu_);
        return tasks_.size();
    }

private:
    void worker_loop() {
        while (true) {
            std::function<void()> task;
            {
                std::unique_lock lock(mu_);
                cv_.wait(lock, [this] { return stop_ || !tasks_.empty(); });
                if (stop_ && tasks_.empty()){
                  return;
                } 
                task = std::move(tasks_.front());
                tasks_.pop();
            }
            task();
        }
    }

    std::vector<std::thread>          workers_;
    std::queue<std::function<void()>> tasks_;
    mutable std::mutex                mu_; //// mutable so that it can be modified by pending() that is a const method
    std::condition_variable           cv_;
    bool                              stop_;


    // std::function<void()> is a type-erased callable:
    // it can hold any callable object that can be invoked as void():
    // - lambda
    // - td::packaged_task<R()>
    // - function pointer


    // void representa a cualquier function o callable type que tiene return void y no arg
    // void print_date() -> void()
    // int get_size() -> int()

    // std ::function is a container that can hold any callable taht we can call as void()


    // std::packaged_task<R()> R es simplemente el tipo de retorno
    // std::packaged_task<int()>
    // std::packaged_task<int(int)> son validos tambien

    // std::packaged_task es uno de los 3 canales de comunicacion con un future


    // ASINC
    // std::future<int> fut = std::async(calcularNumeroSuerte); 
    // int resultado = fut.get();

    // PROMISE
    //     std::promise<int> prom;
    // std::future<int> fut = prom.get_future();

    // // En algún lugar de tu hilo secundario:
    // prom.set_value(42); // Despierta al futuro manual y explícitamente

    // packaged_task
    // Envuelve una función (como std::async) pero
    //  NO lanza ningún hilo por ti (como std::promise).
    //  Te da el objeto listo para que tú decidas dónde y cuándo llamarlo.



};
