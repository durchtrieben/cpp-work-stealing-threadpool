# work-stealing-threadpool

A small C++20 thread pool with one deque per worker and work stealing.

```cpp
#include "ws/thread_pool.hpp"

ws::ThreadPool pool;                          // one worker per hardware thread
std::future<int> answer = pool.submit([] { return 6 * 7; });
pool.post([] { /* fire and forget */ });
```

## How it works

Every worker owns a queue with two deques behind one mutex:

- `local` holds tasks submitted by that worker. The owner takes the newest one
  (LIFO), which keeps recursive work cache-friendly and depth-first.
- `inbox` holds tasks from outside the pool, handed out round-robin and taken
  oldest first.

A worker with nothing of its own steals the oldest task from another queue,
checking its neighbours in turn. In recursive code the oldest task is usually
the largest piece of remaining work, so one steal goes a long way.

**Why mutexes and not a lock-free Chase-Lev deque.** The lock is per worker and
mostly taken by its owner, so contention is low. A Chase-Lev deque depends on
subtle memory orderings, handles only one producer (outside submissions would
need a separate queue anyway) and makes non-trivial task types awkward. Without
a way to check it thoroughly, it isn't worth it here.

**Sleeping.** Idle workers block on a condition variable. Producers only touch
the shared mutex when somebody is actually asleep; the handshake that prevents
lost wake-ups is explained in `worker_loop()`.

## Behaviour worth knowing

**Shutdown drains.** `shutdown()`, also called by the destructor, stops accepting
work from outside and returns once every queued task has run. While draining,
tasks on the pool can still submit more tasks, and those run too. A task that
keeps resubmitting itself therefore keeps the pool alive forever. After
shutdown has started, `submit()` and `post()` from any other thread throw
`std::runtime_error`.

Don't call `shutdown()` from one of the pool's own tasks (it throws
`std::logic_error`), and don't let a task destroy its own pool.

**Waiting inside a task.** `future.get()` on a subtask blocks the worker, and if
all workers do that the pool deadlocks. Use `pool.wait(future)` first: it runs
other queued tasks until the future is ready.

```cpp
auto right = pool.submit([&] { return sum(second_half); });
auto left = sum(first_half);
pool.wait(right);
return left + right.get();
```

**Exceptions.** `submit()` delivers them through the future. A task passed to
`post()` has nowhere to report to, so an escaping exception calls
`std::terminate`.

## Limitations

- No priorities, cancellation or fairness guarantee. Workers prefer their own
  spawned tasks, so outside work can wait a long time while tasks keep spawning.
- `wait()` runs unrelated tasks on top of the waiting one. That uses stack, and
  it can deadlock if such a task needs a lock the waiting task holds. When there
  is nothing to run it polls with a short timed wait.
- Each task costs a heap allocation, and `submit()` another for the future.
- The gain over a single shared queue comes from recursive splitting, where
  tasks spawn tasks and each worker mostly feeds itself. Many tiny tasks fanned
  out flat from one place are another matter, whether that place is an outside
  thread or a single task: with only one producer the time goes into waking and
  contention, and the pool is no better than a single-queue pool and can be
  slower.

## Building

Needs CMake 3.20+ and a C++20 compiler with `std::jthread`. GoogleTest and
Google Benchmark are downloaded at configure time.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/parallel_sum
./build/pool_benchmarks
```

With a multi-config generator such as Visual Studio, pass `--config Release` to
the build and `-C Release` to `ctest`.

| Option | Default | |
|---|---|---|
| `WS_BUILD_TESTS` | `ON` | unit tests |
| `WS_BUILD_BENCHMARKS` | `ON` | benchmarks |
| `WS_BUILD_EXAMPLES` | `ON` | `parallel_sum` |
| `WS_ENABLE_ASAN` | `OFF` | AddressSanitizer, plus UBSan on GCC/Clang |

The benchmarks cover tiny-task throughput, recursive fork-join and an uneven
flat fan-out over 1 to 16 threads, comparing against the single-queue pool in
`bench/single_queue_pool.hpp`. In the uneven case the tasks take microseconds
each, which is coarse enough that both pools balance the load about equally well.

To use it from another project, `add_subdirectory()` this directory (or fetch
it), turn the three build options off and link `ws::thread_pool`.
