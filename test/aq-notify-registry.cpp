/*  aq-notify-registry.cpp Copyright (C) 2026 Qore Technologies, s.r.o.

    Unit tests of the registry that the AQ notification callback finds its subscription in (src/AQNotifyRegistry.h,
    qore#7031): the Oracle client passes a subscription's token, never a pointer, and a notification for a
    subscription that has been removed (stopped, or whose queue was freed) finds nothing.  The header has no
    dependencies, so the test needs neither Qore nor an Oracle client.  Run by aq-notify-registry.qtest and
    test_aq_notify_registry.py.
*/

#include "../src/AQNotifyRegistry.h"

#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

// a stand-in for the private data of a queue
struct Queue {
    int id;
};

// the size of the concurrent test
static constexpr int threads = 4;
static constexpr int rounds = 2000;

static int failures = 0;
static int checks = 0;

static void check(bool ok, const char* label) {
    ++checks;
    if (!ok) {
        ++failures;
        printf("FAILED: %s\n", label);
    }
}

// looks the token up as the notification callback does; returns the queue that the function was called with, or
// nullptr if it was not called
static Queue* lookup(AQNotifyRegistry<Queue>& r, uintptr_t token, bool* called = nullptr) {
    Queue* found = nullptr;
    bool rv = r.with(token, [&found] (Queue* q) {
        found = q;
    });
    if (called) {
        *called = rv;
    }
    return found;
}

int main() {
    Queue q1{1}, q2{2};

    {
        AQNotifyRegistry<Queue> r;
        bool called = true;
        check(!lookup(r, 1, &called) && !called, "an empty registry finds nothing");
        check(!r.contains(1) && !r.size(), "an empty registry has no entries");
        // token 0 is never registered: a subscription's context is never 0
        check(!lookup(r, 0, &called) && !called, "token 0 finds nothing");
        r.remove(0);
        r.remove(7);
        check(!r.size(), "removing a token that is not registered changes nothing");
    }

    {
        AQNotifyRegistry<Queue> r;
        check(!r.add(10, &q1), "a subscription is registered");
        check(!r.add(20, &q2), "a second subscription is registered");
        bool called = false;
        check(lookup(r, 10, &called) == &q1 && called, "a notification finds its own queue");
        check(lookup(r, 20) == &q2, "the notification of another subscription finds the other queue");
        check(!lookup(r, 30, &called) && !called, "an unknown token finds nothing");

        // a stopped subscription: a late notification is dropped, and the other subscription is not affected
        r.remove(10);
        check(!lookup(r, 10, &called) && !called, "a notification of a removed subscription finds nothing");
        check(lookup(r, 20) == &q2, "the other subscription is still found");
        check(r.size() == 1 && !r.contains(10) && r.contains(20), "only the removed subscription is gone");

        // the watchdog restores a subscription with its identifier: it is still registered
        check(!r.add(20, &q2), "registering a token again keeps one entry");
        check(r.size() == 1 && lookup(r, 20) == &q2, "the restored subscription is found");

        // a new subscription of the same queue has a new token: the old one finds nothing
        r.remove(20);
        check(!r.add(21, &q2), "a new subscription of the queue is registered");
        check(!lookup(r, 20) && lookup(r, 21) == &q2, "only the new token finds the queue");
        r.remove(21);
        check(!r.size(), "every subscription is removed");
    }

    // removing a subscription waits for a notification that is using its queue: once remove() returns, the
    // notification has finished with the queue, which can then be freed.  The property holds in every order of the
    // threads: the remover can only return after the function has released the registry's lock
    {
        AQNotifyRegistry<Queue> r;
        Queue* q = new Queue{3};
        check(!r.add(30, q), "a subscription is registered for the remover test");

        std::mutex m;
        std::condition_variable cv;
        bool entered = false;
        bool go = false;
        bool done = false;

        std::thread notifier([&] {
            r.with(30, [&] (Queue* found) {
                std::unique_lock<std::mutex> l(m);
                entered = true;
                cv.notify_all();
                cv.wait(l, [&] { return go; });
                // the queue is still valid here
                check(found->id == 3, "the queue is valid while the notification uses it");
                done = true;
            });
        });
        {
            std::unique_lock<std::mutex> l(m);
            cv.wait(l, [&] { return entered; });
        }
        bool done_when_removed = false;
        std::thread remover([&] {
            r.remove(30);
            std::lock_guard<std::mutex> l(m);
            done_when_removed = done;
        });
        {
            std::lock_guard<std::mutex> l(m);
            go = true;
        }
        cv.notify_all();
        remover.join();
        notifier.join();
        check(done_when_removed, "remove() returns only after the notification has finished with the queue");
        check(!lookup(r, 30), "the removed subscription is not found");
        // the queue is freed only now, as its destructor does after the subscription was removed
        delete q;
    }

    // many subscriptions started and stopped while notifications arrive (checked for data races and use after free
    // with the sanitizers)
    {
        AQNotifyRegistry<Queue> r;
        std::vector<std::thread> workers;
        int bad = 0;
        std::mutex bad_lock;
        for (int t = 0; t < threads; ++t) {
            workers.emplace_back([&r, t, &bad, &bad_lock] {
                for (int i = 0; i < rounds; ++i) {
                    uintptr_t token = (uintptr_t)(t * rounds + i + 1);
                    Queue* q = new Queue{t};
                    if (r.add(token, q)) {
                        delete q;
                        continue;
                    }
                    Queue* found = lookup(r, token);
                    r.remove(token);
                    bool still = lookup(r, token) != nullptr;
                    if (found != q || still) {
                        std::lock_guard<std::mutex> l(bad_lock);
                        ++bad;
                    }
                    delete q;
                }
            });
        }
        std::thread notifier([&r] {
            for (int i = 0; i < threads * rounds; ++i) {
                r.with((uintptr_t)(i + 1), [] (Queue* q) {
                    // reads the queue, which must not have been freed
                    volatile int id = q->id;
                    (void)id;
                });
            }
        });
        for (std::thread& w : workers) {
            w.join();
        }
        notifier.join();
        check(!bad, "each subscription finds its own queue until it is removed, and nothing afterwards");
        check(!r.size(), "every subscription is removed after the concurrent test");
    }

    if (failures) {
        printf("%d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("all %d registry checks passed\n", checks);
    return 0;
}
