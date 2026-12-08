#pragma once

#ifdef _WIN32
#include <ppl.h>
#else
#include <omp.h>
#include <algorithm>
#include <atomic>
#include <exception>
#endif

namespace solar {

template<class Index, class Function>
void parallelFor(Index first, Index last, Function work) {
#ifdef _WIN32
    Concurrency::parallel_for(first, last, work);
#else
    if (last <= first)
        return;
    if (last - first <= 8 || omp_in_parallel()) {
        for (Index i = first; i < last; ++i)
            work(i);
        return;
    }
    const int threads = int(std::min<size_t>(size_t(last - first), omp_get_max_threads()));
    std::atomic_bool failed{false};
    std::exception_ptr error;
    #pragma omp parallel for num_threads(threads)
    for (Index i = first; i < last; ++i) {
        if (!failed.load()) {
            try {
                work(i);
            } catch (...) {
                if (!failed.exchange(true))
                    error = std::current_exception();
            }
        }
    }
    if (error)
        std::rethrow_exception(error);
#endif
}

} // namespace solar
