#include <thread>
#include <future>
#include <chrono>
#include <iostream>
#include <utility>

#include <string>
#include <vector>

/// THREAD -> bajo nivel: controla como se ejecuta

// ASINC, promise, future -> alto nivel : gestion de datos y resultado

/*
  Podemos delegar en un thread una tarea que exiga computacion, pero no tenemos forma de devolver un valor, salvo pasando valores por referencia o con variables globales
*/
int y = 0;
void do_something_heavy(int&x) {
  std::this_thread::sleep_for(std::chrono::seconds(3));
  // simulamos un calculo pesado del valor de x y de y. COMO DEVOLVEMOS x e y ahora?
  // x lo he pasado por referencia, asi que el valor esta fuera. y va a ser una variable global.
  // Son dos soluciones algo ortopedicas
  x = 77;
  y = 56;
}
std::pair<int,int> do_something_heavy_no_ref() {
  std::this_thread::sleep_for(std::chrono::seconds(3));

  int x = 1077;
  y = 1056;
  return {x,y};
}

void do_something_heavy_promise(std::promise<std::pair<int,int>> prom) {
  std::this_thread::sleep_for(std::chrono::seconds(3));

  int x = 1077;
  y = 1056;

  prom.set_value({x,y});
  std::this_thread::sleep_for(std::chrono::seconds(3));
  std::cout << "thread finalise now, but main had the valus long ago\n";
}

void ejercicio_1_thread() {
  int x = 0;
  std::thread a{do_something_heavy,std::ref(x)};

  a.join();
  std::cout << "x: " << x << std::endl;
  std::cout << "y: " << y << std::endl;
}

void ejercicio_2_async() {
  std::pair<int,int> res;
  std::future<std::pair<int,int>> fut = std::async(do_something_heavy_no_ref);

  std::cout << "[Main] Haciendo cálculos en el hilo principal mientras el otro trabaja...\n";

  res = fut.get();
  int x = res.first;
  int y = res.second;

  std::cout << "x: " << x << std::endl;
  std::cout << "y: " << y << std::endl;
}

void ejercicio_3_promise() {
  std::promise<std::pair<int,int>> prom;
  std::future<std::pair<int,int>> fut = prom.get_future();

  std::thread a{do_something_heavy_promise,std::move(prom)};

  std::pair<int,int> res;
  res = fut.get(); // when this will be ready we will get it
  int x = res.first;
  int y = res.second;

  std::cout << "x: " << x << std::endl;
  std::cout << "y: " << y << std::endl;
  a.join();
}

///////////////////////////////////////////////////// EJERCICIO MAS IMPORTANTE:: PACKAGED TASK
std::string tarea_lentaA(){
  std::this_thread::sleep_for(std::chrono::seconds(1));
  return "mateus fernandes";
}

std::string tarea_lentaB() {
  std::this_thread::sleep_for(std::chrono::seconds(1));
  return "bernardo silva";
}
struct OtherCallable {
  std::string operator()() {
    return "haland";
  }
};

void ejercicio_4_packaged_tasks() {
  OtherCallable other;
  std::vector<std::packaged_task<std::string()>> cola_de_tareas;

  std::vector<std::future<std::string>> futuros;

  std::packaged_task<std::string()> t1{tarea_lentaA};
  std::packaged_task<std::string()> t2{tarea_lentaB};
  std::packaged_task<std::string()> t3{[](){ return "julian alvarez"; }};
  std::packaged_task<std::string()> t4{other};

  // get the futures and add them to futuros
  futuros.push_back(t1.get_future());
  futuros.push_back(t2.get_future());
  futuros.push_back(t3.get_future());
  futuros.push_back(t4.get_future());

  // add tareas a la cola de tareas
  cola_de_tareas.push_back(std::move(t1));
  cola_de_tareas.push_back(std::move(t2));
  cola_de_tareas.push_back(std::move(t3));
  cola_de_tareas.push_back(std::move(t4));

  std::cout << "[Main] Hemos guardado " << cola_de_tareas.size() << " tareas en la cola.\n";
  std::cout << "[Main] Lanzando un hilo trabajador para que procese la cola...\n";

  // EXPLICACION DE PORQUE PASAR cola de tareas como capura por move al lambda y no como argymento. Si no, tienes que pasar el argento al thread como segundo argumento de la manera habitual
  // std::thread worker_thread{
  //   [](std::vector<std::packaged_task<std::string()>> cola) {
  //       for (auto& tarea : cola) {
  //           tarea();
  //       }
  //   }, 
  //   std::move(cola_de_tareas) // 2. Tienes que pasarlo AQUÍ abajo también
  // };

  std::thread worker_thread{[cola = std::move(cola_de_tareas)]() mutable {
    // MUTABLE EXPLICACION
    // Por defecto, C++ asume que cualquier variable que una función lambda capture por valor (es decir, una copia o un objeto movido como nuestro cola) 
    // debe ser de solo lectura (const) dentro del cuerpo de la lambda. C++ hace esto para protegerte de modificar copias locales por accidente.
    std::cout << "[Trabajador] Empezando a procesar las tareas...\n";

    for (auto& tarea : cola) {
      tarea();
    }
    std::cout << "[Trabajador] Todas las tareas de la lista han sido ejecutadas.\n";
  }};

      // 7. En el hilo principal (main), podemos recuperar todos los resultados de forma limpia
    std::cout << "[Main] Esperando los resultados...\n";
    for (size_t i = 0; i < futuros.size(); ++i) {
        // .get() esperará si el hilo trabajador aún no ha ejecutado esa tarea específica
        std::cout << "Resultado de la tarea " << i << ": " << futuros[i].get() << "\n";
    }

    worker_thread.join();

}




int main() {
  ejercicio_1_thread();
  std::cout << "----------------------\n";
  ejercicio_2_async();
  std::cout << "----------------------\n";
  ejercicio_3_promise();
  std::cout << "----------------------\n";
  ejercicio_4_packaged_tasks();

}


