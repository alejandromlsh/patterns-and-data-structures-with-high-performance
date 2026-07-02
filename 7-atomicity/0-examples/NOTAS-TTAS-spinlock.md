Previous implementation uses a Test-And-Set (TAS) pattern. 
The exchange operation is an atomic Read-Modify-Write (RMW) instruction. 
Under the hood, RMW instructions require the CPU core to gain exclusive access to the cache line (modifying its state in the MESI protocol).

When multiple threads spin on locked_.exchange(...), they continuously steal the cache line from each other over the CPU interconnect, 
causing a massive flood of cache coherency traffic. This degrades the performance of the entire system, even for threads not involved with the lock.

To fix this, you should upgrade to a Test-and-Test-And-Set (TTAS) pattern. 
Instead of spinning on an RMW operation, you spin on a standard, relaxed load. 
Since multiple cores can share a cache line in the "Shared" state for reading, 
they will spin locally in their L1 caches without generating cross-core traffic until the lock is released

### Cache line and Caches

**L1** and **L2** are privates caches of each core. RAM is the main memory system and it is slow.

Memory is moved from the RAM to the **L1 and L2** in blocks of 64bytes called **CACHE LINES**

If core 1 is going to modidy data in an atomic way it must ensure that no other core is reading or modifying the old stale data in ram at that moment. 

To guarantee atomicity of a operation like exchange or compare_exchange (READ-MODIFY-WRITE) operations, the core gain exclusive access to that cache line.
So it forces other cores to invalidate and throw away cacheed copies of that line

## MESI PROTOCOL

The MESI protocol is the standard state machine used by multi-core processors to keep everyone's individual L1/L2 caches synchronized (coherent). 

- Modified (M): This core has modified the cache line. The data in this cache is the only valid copy; the data in main RAM is now stale.

- Exclusive (E): This core has the only copy of the cache line, but it has not modified it yet. It matches the data in RAM.

- Shared (S): Multiple cores have copies of this cache line in their caches. The data is exactly the same as in RAM, and all cores can read it freely without talking to each other.

- Invalid (I): The data in this cache line is stale and cannot be used because another core has modified it


When we use a RMW operation like exhange or compare_exchange  it sends a message to the rest of the CPUs demanding to move the cache line to the Modified or Exclusive

En el caso del codigo en el ejemplo 2 tenemos lo siguiente:

```cpp
while (locked_.exchange(true, std::memory_order_acquire)) {
    _mm_pause();
}
```
If the lock is held by Core 1, and Cores 2, 3, and 4 are waiting for it, they are all stuck in this while loop, continuously executing the exchange instruction.

Because exchange is an atomic RMW instruction, every single time Cores 2, 3, and 4 execute it, they demand exclusive access to the cache line.

- Core 2 demands exclusive access, invalidating the line on Cores 3 and 4.
- A nanosecond later, Core 3 demands exclusive access, invalidating Core 2.
- Core 4 demands exclusive access, invalidating Core 3.
This causes a massive storm of invalidation messages on the CPU interconnect bus. 
The cache line constantly "ping-pongs" back and forth between the cores. 
This bus traffic is so heavy that it can actually slow down Core 1 

Esto lo solucionamos con un inner loop, que realiza un **load** con **memory_order_relax**. A normal load pone la cache line en un shared state, y eso significa
que los cores 2,3,4 pueden leer el valor de sus caches internas sin mandar mensajes al bus que los intercontecta.

Cuando el core 1 acaba, y escribe falso, lo hace demandando el Modify state usando **memory_order_release** y por tanto invalida las copias locales en 2,3,4
estos cores salen del loop, intentan el exchange y uno de ellos ganara.

```cpp
void lock() {
  for (;;) {
    // 1st Test: Try to grab it. If we get it, return.
    if (!locked_.exchange(true, std::memory_order_acquire)) { return; }
    
    // 2nd Test: Spin purely locally on a normal read
    while (locked_.load(std::memory_order_relaxed)) {
      _mm_pause();
    }
  }
}
```
Here is exactly how MESI makes this faster:

When the lock is held by Core 1, Cores 2, 3, and 4 enter the inner while loop, doing a simple .load().

A normal load moves the cache line into the Shared (S) state for Cores 2, 3, and 4.

Because the line is Shared, Cores 2, 3, and 4 can read the value directly from their own local L1 caches incredibly fast, without sending any messages on the interconnect bus.

There is no cache line ping-ponging, and no bus traffic. Core 1 is free to finish its work without interference.

When Core 1 unlocks it (by writing false), it demands the Modified state, invalidating the copies on Cores 2, 3, and 4.

This invalidation kicks Cores 2, 3, and 4 out of the inner loop. They then try the exchange again, and one of them will win.
In HFT systems, minimizing cross-core cache invalidation traffic is a fundamental rule of low-latency optimization.