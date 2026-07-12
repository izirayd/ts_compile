#include <tsc/machine.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <intrin.h>

namespace {

using Clock = std::chrono::steady_clock;
using Signature = std::int64_t(std::int64_t);
using Published = tsc::mc::PublishedFunction<Signature>;

constexpr std::size_t measurement_runs = 7;
constexpr double minimum_batch_seconds = 0.200;
constexpr double calibration_target_seconds = 0.250;
constexpr std::uint64_t input_mask = (std::uint64_t{1} << 20) - 1;
constexpr std::uint64_t state_step = 0x9E3779B97F4A7C15ULL;

std::atomic<std::uint64_t> checksum_sink{0};
std::atomic<std::uint64_t> seed_source{
    static_cast<std::uint64_t>(Clock::now().time_since_epoch().count())};

struct TimedBatch final {
    double seconds = 0.0;
    std::uint64_t operations = 0;
    std::uint64_t checksum = 0;
};

struct Statistics final {
    double minimum = 0.0;
    double median = 0.0;
    double maximum = 0.0;
};

struct Measurement final {
    std::string name;
    std::string unit;
    Statistics values;
    std::uint64_t iterations = 0;
    double minimum_batch_ms = 0.0;
    std::uint64_t checksum = 0;
};

struct ConcurrentBatch final {
    double seconds = 0.0;
    std::uint64_t calls = 0;
    std::uint64_t updates = 0;
    std::uint64_t errors = 0;
    std::uint64_t checksum = 0;
};

struct ConcurrentMeasurement final {
    Statistics calls_per_second;
    Statistics updates_per_second;
    std::uint64_t calls = 0;
    std::uint64_t updates = 0;
    std::uint64_t errors = 0;
    std::uint64_t checksum = 0;
    double minimum_window_ms = 0.0;
};

[[nodiscard]] std::uint64_t next_seed() noexcept {
    return seed_source.fetch_add(state_step, std::memory_order_relaxed);
}

[[nodiscard]] std::uint64_t combine_checksum(const std::uint64_t current,
                                             const std::uint64_t value) noexcept {
    return current ^ (value + state_step + (current << 6U) + (current >> 2U));
}

void consume_checksum(const std::uint64_t checksum) noexcept {
    checksum_sink.fetch_xor(checksum, std::memory_order_relaxed);
}

__declspec(noinline) std::int64_t native_add_one(const std::int64_t value) noexcept {
    return value + 1;
}

[[nodiscard]] tsc::mc::CodeBuffer make_version(const std::int32_t increment) {
    using namespace tsc::mc::x64;

    Assembler assembler;
    assembler.endbr64()
             .mov(Reg::rax, Reg::rcx)
             .add(Reg::rax, increment)
             .ret();
    return std::move(assembler).finish();
}

template <class Callable>
__declspec(noinline) TimedBatch run_call_batch(const std::uint64_t iterations,
                                                const std::uint64_t seed,
                                                Callable&& callable) {
    std::uint64_t state = seed;
    std::uint64_t checksum = 0;

    const auto start = Clock::now();
    for (std::uint64_t index = 0; index < iterations; ++index) {
        state += state_step;
        const auto input = static_cast<std::int64_t>((state >> 32U) & input_mask);
        checksum += static_cast<std::uint64_t>(callable(input));
    }
    const auto finish = Clock::now();

    checksum = combine_checksum(checksum, state);
    consume_checksum(checksum);
    return {std::chrono::duration<double>(finish - start).count(), iterations, checksum};
}

__declspec(noinline) TimedBatch run_update_batch(const std::uint64_t iterations,
                                                  const std::uint64_t seed,
                                                  const Published& v1,
                                                  const Published& v2) {
    tsc::mc::FunctionSlot<Signature> slot(v1);
    std::uint64_t checksum = seed;

    const auto start = Clock::now();
    for (std::uint64_t index = 0; index < iterations; ++index) {
        if ((index & 1U) == 0U) {
            slot.update(v2);
            checksum += 2;
        } else {
            slot.update(v1);
            checksum += 1;
        }
    }
    const auto finish = Clock::now();

    const auto expected = (iterations & 1U) == 0U ? std::int64_t{42} : std::int64_t{43};
    const auto observed = slot(41);
    if (observed != expected) {
        throw std::runtime_error("FunctionSlot::update validation failed");
    }

    checksum = combine_checksum(checksum, static_cast<std::uint64_t>(observed));
    consume_checksum(checksum);
    return {std::chrono::duration<double>(finish - start).count(), iterations, checksum};
}

__declspec(noinline) TimedBatch run_publish_batch(const std::uint64_t iterations,
                                                   const std::uint64_t seed,
                                                   const tsc::mc::CodeBuffer& code) {
    constexpr std::uint64_t publications_per_chunk = 1024;

    tsc::mc::CodeArena arena;
    std::vector<Published> keep_alive;
    keep_alive.reserve(static_cast<std::size_t>(
        std::min(iterations, publications_per_chunk)));

    double measured_seconds = 0.0;
    std::uint64_t checksum = seed;
    std::uint64_t completed = 0;

    while (completed < iterations) {
        keep_alive.clear();
        const auto chunk_size = std::min(publications_per_chunk, iterations - completed);

        const auto start = Clock::now();
        for (std::uint64_t index = 0; index < chunk_size; ++index) {
            auto version = arena.publish<Signature>(code);
            checksum += static_cast<std::uint64_t>(
                reinterpret_cast<std::uintptr_t>(version.address()));
            checksum += static_cast<std::uint64_t>(version.size());
            keep_alive.push_back(std::move(version));
        }
        const auto finish = Clock::now();
        measured_seconds += std::chrono::duration<double>(finish - start).count();

        if (keep_alive.empty() || keep_alive.back()(41) != 42) {
            throw std::runtime_error("CodeArena::publish validation failed");
        }
        completed += chunk_size;
        // clear() at the start of the next chunk happens outside timed regions,
        // so reclamation/VirtualFree is not charged to CodeArena::publish.
    }

    consume_checksum(checksum);
    return {measured_seconds, iterations, checksum};
}

[[nodiscard]] Statistics summarize(std::vector<double> samples) {
    if (samples.size() != measurement_runs) {
        throw std::logic_error("unexpected sample count");
    }
    std::sort(samples.begin(), samples.end());
    return {samples.front(), samples[samples.size() / 2], samples.back()};
}

[[nodiscard]] std::uint64_t enlarged_iteration_count(const std::uint64_t current,
                                                      const double seconds) {
    const double safe_seconds = std::max(seconds, 1.0e-9);
    const auto ratio = std::clamp(calibration_target_seconds / safe_seconds, 1.25, 32.0);
    const auto estimate = std::ceil(static_cast<long double>(current) * ratio);
    if (estimate > static_cast<long double>(std::numeric_limits<std::uint64_t>::max())) {
        throw std::overflow_error("benchmark iteration count overflow");
    }
    const auto enlarged = static_cast<std::uint64_t>(estimate);
    if (enlarged <= current) {
        throw std::overflow_error("benchmark iteration count did not grow");
    }
    return enlarged;
}

template <class Runner>
[[nodiscard]] std::uint64_t calibrate_iterations(Runner&& runner,
                                                 const std::uint64_t initial_iterations) {
    // A discarded batch warms code, data, and the CPU before calibration.
    static_cast<void>(runner(initial_iterations, next_seed()));

    auto iterations = initial_iterations;
    for (;;) {
        const auto batch = runner(iterations, next_seed());
        if (batch.seconds >= calibration_target_seconds) {
            return iterations;
        }
        iterations = enlarged_iteration_count(iterations, batch.seconds);
    }
}

template <class Runner>
[[nodiscard]] Measurement measure_operation(std::string name,
                                             std::string unit,
                                             const double seconds_to_unit,
                                             const std::uint64_t initial_iterations,
                                             Runner&& runner) {
    auto iterations = calibrate_iterations(runner, initial_iterations);

    // One full discarded batch is the final warm-up at the calibrated size.
    static_cast<void>(runner(iterations, next_seed()));

    for (;;) {
        std::vector<double> normalized;
        normalized.reserve(measurement_runs);
        auto aggregate_checksum = std::uint64_t{0};
        auto minimum_batch = std::numeric_limits<double>::infinity();
        bool must_restart = false;

        for (std::size_t run = 0; run < measurement_runs; ++run) {
            const auto batch = runner(iterations, next_seed());
            if (batch.operations != iterations || batch.seconds <= 0.0) {
                throw std::runtime_error("invalid benchmark batch");
            }
            if (batch.seconds < minimum_batch_seconds) {
                iterations = enlarged_iteration_count(iterations, batch.seconds);
                static_cast<void>(runner(iterations, next_seed()));
                must_restart = true;
                break;
            }

            normalized.push_back(batch.seconds * seconds_to_unit /
                                 static_cast<double>(iterations));
            minimum_batch = std::min(minimum_batch, batch.seconds);
            aggregate_checksum = combine_checksum(
                aggregate_checksum, batch.checksum ^ static_cast<std::uint64_t>(run));
        }

        if (!must_restart) {
            return {std::move(name), std::move(unit), summarize(std::move(normalized)),
                    iterations, minimum_batch * 1000.0, aggregate_checksum};
        }
    }
}

struct alignas(64) WorkerTotals final {
    std::uint64_t operations = 0;
    std::uint64_t checksum = 0;
    std::uint64_t errors = 0;
    std::array<std::byte, 40> cache_line_padding{};
};

[[nodiscard]] ConcurrentBatch run_concurrent_batch(const std::chrono::milliseconds duration,
                                                    const unsigned caller_count,
                                                    const Published& v1,
                                                    const Published& v2) {
    tsc::mc::FunctionSlot<Signature> slot(v1);
    std::vector<WorkerTotals> caller_totals(caller_count);
    WorkerTotals updater_totals;

    std::atomic<unsigned> ready{0};
    std::atomic<unsigned> finished{0};
    std::atomic<bool> start{false};
    std::atomic<bool> stop{false};

    std::vector<std::thread> callers;
    callers.reserve(caller_count);
    for (unsigned worker = 0; worker < caller_count; ++worker) {
        callers.emplace_back([&, worker] {
            auto& totals = caller_totals[worker];
            auto state = next_seed();
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }

            try {
                while (!stop.load(std::memory_order_acquire)) {
                    state += state_step;
                    const auto input = static_cast<std::int64_t>((state >> 32U) & input_mask);
                    const auto result = slot(input);
                    if (result != input + 1 && result != input + 2) {
                        ++totals.errors;
                    }
                    totals.checksum += static_cast<std::uint64_t>(result);
                    ++totals.operations;
                }
            } catch (...) {
                ++totals.errors;
            }
            totals.checksum = combine_checksum(totals.checksum, state);
            finished.fetch_add(1, std::memory_order_release);
        });
    }

    std::thread updater([&] {
        ready.fetch_add(1, std::memory_order_release);
        while (!start.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }

        try {
            bool select_v2 = true;
            while (!stop.load(std::memory_order_acquire)) {
                if (select_v2) {
                    slot.update(v2);
                    updater_totals.checksum += 2;
                } else {
                    slot.update(v1);
                    updater_totals.checksum += 1;
                }
                select_v2 = !select_v2;
                ++updater_totals.operations;
            }
        } catch (...) {
            ++updater_totals.errors;
        }
        finished.fetch_add(1, std::memory_order_release);
    });

    const auto worker_count = caller_count + 1;
    while (ready.load(std::memory_order_acquire) != worker_count) {
        std::this_thread::yield();
    }

    const auto begin = Clock::now();
    start.store(true, std::memory_order_release);
    std::this_thread::sleep_until(begin + duration);
    stop.store(true, std::memory_order_release);
    while (finished.load(std::memory_order_acquire) != worker_count) {
        std::this_thread::yield();
    }
    const auto end = Clock::now();

    updater.join();
    for (auto& caller : callers) {
        caller.join();
    }

    ConcurrentBatch batch;
    batch.seconds = std::chrono::duration<double>(end - begin).count();
    batch.updates = updater_totals.operations;
    batch.errors = updater_totals.errors;
    batch.checksum = updater_totals.checksum;
    for (const auto& totals : caller_totals) {
        batch.calls += totals.operations;
        batch.errors += totals.errors;
        batch.checksum = combine_checksum(batch.checksum, totals.checksum);
    }
    consume_checksum(batch.checksum);
    return batch;
}

[[nodiscard]] ConcurrentMeasurement measure_concurrent(const unsigned caller_count,
                                                        const Published& v1,
                                                        const Published& v2) {
    constexpr auto duration = std::chrono::milliseconds{250};

    // Discarded warm-up uses the exact same thread topology and operation mix.
    static_cast<void>(run_concurrent_batch(duration, caller_count, v1, v2));

    std::vector<double> call_rates;
    std::vector<double> update_rates;
    call_rates.reserve(measurement_runs);
    update_rates.reserve(measurement_runs);

    ConcurrentMeasurement measurement;
    measurement.minimum_window_ms = std::numeric_limits<double>::infinity();
    for (std::size_t run = 0; run < measurement_runs; ++run) {
        const auto batch = run_concurrent_batch(duration, caller_count, v1, v2);
        if (batch.seconds < minimum_batch_seconds || batch.calls == 0 || batch.updates == 0) {
            throw std::runtime_error("invalid concurrent benchmark batch");
        }

        call_rates.push_back(static_cast<double>(batch.calls) / batch.seconds);
        update_rates.push_back(static_cast<double>(batch.updates) / batch.seconds);
        measurement.calls += batch.calls;
        measurement.updates += batch.updates;
        measurement.errors += batch.errors;
        measurement.checksum = combine_checksum(
            measurement.checksum, batch.checksum ^ static_cast<std::uint64_t>(run));
        measurement.minimum_window_ms = std::min(measurement.minimum_window_ms,
                                                 batch.seconds * 1000.0);
    }

    measurement.calls_per_second = summarize(std::move(call_rates));
    measurement.updates_per_second = summarize(std::move(update_rates));
    return measurement;
}

[[nodiscard]] std::string cpu_brand() {
    std::array<int, 4> registers{};
    __cpuid(registers.data(), static_cast<int>(0x80000000U));
    if (static_cast<unsigned>(registers[0]) < 0x80000004U) {
        return "unknown x64 CPU";
    }

    std::array<char, 49> brand{};
    for (unsigned leaf = 0; leaf < 3; ++leaf) {
        __cpuid(registers.data(), static_cast<int>(0x80000002U + leaf));
        std::memcpy(brand.data() + leaf * 16, registers.data(), 16);
    }

    std::string result(brand.data());
    const auto first = result.find_first_not_of(' ');
    if (first == std::string::npos) {
        return "unknown x64 CPU";
    }
    result.erase(0, first);
    const auto last = result.find_last_not_of(' ');
    result.erase(last + 1);
    return result;
}

void print_measurement(const Measurement& measurement) {
    std::cout << std::left << std::setw(29) << measurement.name << std::right
              << " median=" << std::fixed << std::setprecision(3) << measurement.values.median
              << ' ' << measurement.unit
              << "  min=" << measurement.values.minimum
              << "  max=" << measurement.values.maximum
              << "  iterations=" << measurement.iterations
              << "  min_batch=" << std::setprecision(1) << measurement.minimum_batch_ms << " ms"
              << "  checksum=0x" << std::hex << measurement.checksum << std::dec << '\n';
}

void print_rate(std::string_view name, const Statistics& statistics) {
    std::cout << std::left << std::setw(29) << name << std::right
              << " median=" << std::fixed << std::setprecision(0) << statistics.median << "/s"
              << "  min=" << statistics.minimum
              << "  max=" << statistics.maximum << '\n';
}

} // namespace

int main() {
    try {
        using tsc::mc::CodeArena;
        using tsc::mc::ExecutableMemory;
        using tsc::mc::FunctionSlot;

        const auto hardware_threads = std::max(1U, std::thread::hardware_concurrency());
        const auto available_callers = hardware_threads > 1 ? hardware_threads - 1 : 2U;
        const auto caller_threads = std::clamp(available_callers, 2U, 8U);

        std::cout << "tsc_machine Windows x64 JIT benchmark\n"
                  << "CPU: " << cpu_brand() << '\n'
                  << "logical CPUs: " << hardware_threads
                  << ", concurrent callers: " << caller_threads << ", updater threads: 1\n"
                  << "timer: std::chrono::steady_clock, runs: " << measurement_runs
                  << ", calibrated batch minimum: 200 ms\n\n";

        // Code generation and all setup below happen before any measured batch.
        const auto code_v1 = make_version(1);
        const auto code_v2 = make_version(2);

        auto raw_memory = ExecutableMemory::copy_of(code_v1.bytes());
        const auto raw_entry = raw_memory.entry<Signature>();

        CodeArena arena;
        const auto v1 = arena.publish<Signature>(code_v1);
        const auto v2 = arena.publish<Signature>(code_v2);
        FunctionSlot<Signature> stable_slot(v1);

        const auto native = measure_operation(
            "native noinline baseline", "ns/call", 1.0e9, 1U << 16U,
            [](const std::uint64_t iterations, const std::uint64_t seed) {
                return run_call_batch(iterations, seed, [](const std::int64_t value) {
                    return native_add_one(value);
                });
            });
        const auto raw = measure_operation(
            "ExecutableMemory::entry", "ns/call", 1.0e9, 1U << 16U,
            [raw_entry](const std::uint64_t iterations, const std::uint64_t seed) {
                return run_call_batch(iterations, seed, raw_entry);
            });
        const auto published = measure_operation(
            "PublishedFunction", "ns/call", 1.0e9, 1U << 14U,
            [&v1](const std::uint64_t iterations, const std::uint64_t seed) {
                return run_call_batch(iterations, seed, [&v1](const std::int64_t value) {
                    return v1(value);
                });
            });
        const auto stable = measure_operation(
            "FunctionSlot stable call", "ns/call", 1.0e9, 1U << 14U,
            [&stable_slot](const std::uint64_t iterations, const std::uint64_t seed) {
                return run_call_batch(iterations, seed,
                                      [&stable_slot](const std::int64_t value) {
                                          return stable_slot(value);
                                      });
            });
        const auto update = measure_operation(
            "FunctionSlot::update", "ns/update", 1.0e9, 1U << 12U,
            [&v1, &v2](const std::uint64_t iterations, const std::uint64_t seed) {
                return run_update_batch(iterations, seed, v1, v2);
            });
        const auto publish = measure_operation(
            "CodeArena::publish", "\xC2\xB5s/publish", 1.0e6, 64,
            [&code_v1](const std::uint64_t iterations, const std::uint64_t seed) {
                return run_publish_batch(iterations, seed, code_v1);
            });
        const auto concurrent = measure_concurrent(caller_threads, v1, v2);

        print_measurement(native);
        print_measurement(raw);
        print_measurement(published);
        print_measurement(stable);
        print_measurement(update);
        print_measurement(publish);
        std::cout << '\n';
        print_rate("concurrent calls", concurrent.calls_per_second);
        print_rate("concurrent updates", concurrent.updates_per_second);
        std::cout << "concurrent totals: calls=" << concurrent.calls
                  << ", updates=" << concurrent.updates
                  << ", errors=" << concurrent.errors
                  << ", min_window=" << std::fixed << std::setprecision(1)
                  << concurrent.minimum_window_ms << " ms"
                  << ", checksum=0x" << std::hex << concurrent.checksum << std::dec << '\n'
                  << "checksum sink: 0x" << std::hex
                  << checksum_sink.load(std::memory_order_relaxed) << std::dec << "\n\n"
                  << "FunctionSlot uses atomic shared_ptr snapshots; its call result includes\n"
                  << "the cost of pinning the published version's lifetime, not only an indirect call.\n"
                  << "Treat these as one-machine samples; repeat runs before drawing conclusions.\n";

        return concurrent.errors == 0 ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << "benchmark failed: " << error.what() << '\n';
        return 1;
    }
}
