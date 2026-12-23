// How much memory the CPU moves while something is measured. Programs that move much of it slow the GPU down at full clock,
// so a GPU time counts only if this was quiet. Load on the CPU alone does no harm.
//   memwatch LOG COMMAND [ARGUMENT...]   runs the command, writes every 250 ms to LOG, one line of verdict on stderr;
//                                        the exit code is that of the command
//   memwatch --beside                    watches once a second until SIGTERM or until its parent ends, then says one line
// Reads IOReport, a private interface of macOS, without admin rights. A measuring tool, not part of the engine.
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <dlfcn.h>
#include <spawn.h>
#include <sys/event.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

extern char** environ;

namespace {

// MB/s from the CPU, the measured program's own share included. Up to here the GPU loses under 2 % (Mac mini M4, see
// docs/architecture/validation.md).
constexpr double kLimit = 8000;
constexpr double kGpuUsed = 0.3;  // for a verdict only intervals count in which the GPU worked for this share of the time

template <class F> F symbol(const char* name) {
    static void* library = dlopen("/usr/lib/libIOReport.dylib", RTLD_NOW);
    void* p = library != nullptr ? dlsym(library, name) : nullptr;
    if (p == nullptr) {
        std::fprintf(stderr, "memwatch: this macOS has no %s\n", name);
        std::exit(125);
    }
    return reinterpret_cast<F>(p);
}
const auto copy_channels = symbol<CFMutableDictionaryRef (*)(CFStringRef, CFStringRef, std::uint64_t, std::uint64_t, std::uint64_t)>("IOReportCopyChannelsInGroup");
const auto subscribe = symbol<CFTypeRef (*)(void*, CFMutableDictionaryRef, CFMutableDictionaryRef*, std::uint64_t, CFTypeRef)>("IOReportCreateSubscription");
const auto take_sample = symbol<CFDictionaryRef (*)(CFTypeRef, CFMutableDictionaryRef, CFTypeRef)>("IOReportCreateSamples");
const auto difference = symbol<CFDictionaryRef (*)(CFDictionaryRef, CFDictionaryRef, CFTypeRef)>("IOReportCreateSamplesDelta");
const auto channel_name = symbol<CFStringRef (*)(CFDictionaryRef)>("IOReportChannelGetChannelName");
const auto state_count = symbol<int (*)(CFDictionaryRef)>("IOReportStateGetCount");
const auto state_name = symbol<CFStringRef (*)(CFDictionaryRef, int)>("IOReportStateGetNameForIndex");
const auto residency = symbol<std::int64_t (*)(CFDictionaryRef, int)>("IOReportStateGetResidency");
const auto value = symbol<std::int64_t (*)(CFDictionaryRef, int)>("IOReportSimpleGetIntegerValue");

std::string text(CFStringRef s) {
    std::array<char, 128> buffer{};
    return s != nullptr && CFStringGetCString(s, buffer.data(), buffer.size(), kCFStringEncodingUTF8) ? buffer.data() : "";
}
double now() {
    timeval t{};
    gettimeofday(&t, nullptr);
    return static_cast<double>(t.tv_sec) + static_cast<double>(t.tv_usec) * 1e-6;
}
CFArrayRef channels(CFDictionaryRef d) { return static_cast<CFArrayRef>(CFDictionaryGetValue(d, CFSTR("IOReportChannels"))); }

constexpr std::array<std::string_view, 4> kCpu{"ECPU DCS RD", "ECPU DCS WR", "PCPU DCS RD", "PCPU DCS WR"};
constexpr std::array<std::string_view, 2> kGpu{"GFX DCS RD", "GFX DCS WR"};
bool one_of(auto& names, std::string_view name) { return std::ranges::find(names, name) != names.end(); }

// The channels that are read, and no others: a sample of all would cost several times as much.
CFMutableDictionaryRef wanted() {
    CFMutableDictionaryRef result = copy_channels(CFSTR("GPU Stats"), CFSTR("GPU Performance States"), 0, 0, 0);
    const CFMutableDictionaryRef memory = copy_channels(CFSTR("AMC Stats"), CFSTR("Perf Counters"), 0, 0, 0);
    if (result == nullptr || memory == nullptr) return nullptr;
    const CFMutableArrayRef list = CFArrayCreateMutable(nullptr, 0, &kCFTypeArrayCallBacks);
    for (const CFDictionaryRef from : {CFDictionaryRef(result), CFDictionaryRef(memory)}) {
        for (CFIndex i = 0; i < CFArrayGetCount(channels(from)); ++i) {
            const auto c = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(channels(from), i));
            const std::string name = text(channel_name(c));
            if (name == "GPUPH" || one_of(kCpu, name) || one_of(kGpu, name)) CFArrayAppendValue(list, c);
        }
    }
    CFDictionarySetValue(result, CFSTR("IOReportChannels"), list);
    CFRelease(list);
    CFRelease(memory);
    return result;
}

// The GPU's clock steps in MHz, from the device tree: pairs of frequency and voltage.
std::vector<double> clocks() {
    std::vector<double> out;
    io_iterator_t it = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("AppleARMIODevice"), &it) != KERN_SUCCESS) return out;
    for (io_object_t o = IOIteratorNext(it); o != 0; o = IOIteratorNext(it)) {
        io_name_t name{};
        IORegistryEntryGetName(o, name);
        const auto data = std::strcmp(name, "pmgr") == 0 ? static_cast<CFDataRef>(IORegistryEntryCreateCFProperty(o, CFSTR("voltage-states9"), nullptr, 0)) : nullptr;
        IOObjectRelease(o);
        if (data == nullptr) continue;
        for (CFIndex at = 0; at + 8 <= CFDataGetLength(data); at += 8) {
            std::uint32_t hertz = 0;
            std::memcpy(&hertz, CFDataGetBytePtr(data) + at, 4);
            out.push_back(hertz * 1e-6);
        }
        CFRelease(data);
    }
    IOObjectRelease(it);
    return out;
}

struct Interval {
    double time = 0, mhz = 0, gpu_used = 0, cpu = 0, gpu = 0;  // traffic in MB/s
};

class Watch {
public:
    Watch() : steps_(clocks()) {
        const CFMutableDictionaryRef channels = wanted();
        if (channels != nullptr) subscription_ = subscribe(nullptr, channels, &got_, 0, nullptr);
        if (subscription_ == nullptr) {
            std::fprintf(stderr, "memwatch: this Mac does not report memory traffic\n");
            std::exit(125);
        }
        last_ = take_sample(subscription_, got_, nullptr);
        from_ = now();
    }

    // Since the last call.
    Interval next() {
        const CFDictionaryRef sample = take_sample(subscription_, got_, nullptr);
        Interval r{.time = now()};
        const CFDictionaryRef delta = difference(last_, sample, nullptr);
        const double scale = 1e-6 / std::max(r.time - from_, 1e-3);
        for (CFIndex i = 0; i < CFArrayGetCount(channels(delta)); ++i) {
            const auto c = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(channels(delta), i));
            const std::string name = text(channel_name(c));
            if (one_of(kCpu, name)) r.cpu += static_cast<double>(value(c, 0)) * scale;
            else if (one_of(kGpu, name)) r.gpu += static_cast<double>(value(c, 0)) * scale;
            else clock_of(c, r);
        }
        CFRelease(delta);
        CFRelease(last_);
        last_ = sample;
        length_ = r.time - from_;
        from_ = r.time;
        return r;
    }
    double length() const { return length_; }

private:
    void clock_of(CFDictionaryRef c, Interval& r) const {
        double total = 0, used = 0, sum = 0;
        for (int i = 0; i < state_count(c); ++i) {
            const auto time = static_cast<double>(residency(c, i));
            const std::string s = text(state_name(c, i));
            total += time;
            const std::size_t step = s.starts_with('P') ? static_cast<std::size_t>(std::atoi(s.c_str() + 1)) : 0;
            if (step == 0 || step >= steps_.size()) continue;
            used += time;
            sum += time * steps_[step];
        }
        r.mhz = used > 0 ? sum / used : 0;
        r.gpu_used = total > 0 ? used / total : 0;
    }

    std::vector<double> steps_;
    CFTypeRef subscription_ = nullptr;
    CFMutableDictionaryRef got_ = nullptr;
    CFDictionaryRef last_ = nullptr;
    double from_ = 0, length_ = 0;
};

double at(std::vector<double> v, double share) {
    if (v.empty()) return 0;
    std::ranges::sort(v);
    return v[std::min(v.size() - 1, static_cast<std::size_t>(share * static_cast<double>(v.size())))];
}

int beside() {
    const int queue = kqueue();
    std::array<struct kevent, 2> wait{};
    EV_SET(&wait[0], SIGTERM, EVFILT_SIGNAL, EV_ADD, 0, 0, nullptr);
    EV_SET(&wait[1], getppid(), EVFILT_PROC, EV_ADD, NOTE_EXIT, 0, nullptr);
    if (kevent(queue, wait.data(), 2, nullptr, 0, nullptr) != 0) return 125;
    // Only now: whoever sends SIGTERM waits for the end, so one that comes earlier must end the process as usual.
    signal(SIGTERM, SIG_IGN);
    signal(SIGINT, SIG_IGN);
    Watch watch;
    std::vector<double> cpu;
    for (bool running = true; running;) {
        const timespec second{1, 0};
        struct kevent event{};
        running = kevent(queue, nullptr, 0, &event, 1, &second) == 0;
        const Interval r = watch.next();
        if (watch.length() > 0.2) cpu.push_back(r.cpu);
    }
    if (cpu.empty()) return 0;  // too short to say anything
    const double over = static_cast<double>(std::ranges::count_if(cpu, [](double v) { return v > kLimit; })) / static_cast<double>(cpu.size());
    std::fprintf(stderr, "memory traffic of the CPU: median %.1f GB/s, highest %.1f%s\n", at(cpu, 0.5) * 1e-3, at(cpu, 1) * 1e-3, over > 0.05 ? "; over 8 GB/s, so GPU times of this run do not count" : "");
    return 0;
}

int run(char** argv) {
    std::FILE* log = std::fopen(argv[1], "w");
    if (log == nullptr) {
        std::fprintf(stderr, "memwatch: cannot write %s\n", argv[1]);
        return 125;
    }
    std::fprintf(log, "unix_time,gpu_mhz,gpu_used,cpu_mb_s,gpu_mb_s\n");
    Watch watch;
    pid_t child = 0;
    if (const int e = posix_spawnp(&child, argv[2], nullptr, nullptr, argv + 2, environ); e != 0) {
        std::fprintf(stderr, "memwatch: %s: %s\n", argv[2], std::strerror(e));
        return 127;
    }
    const int queue = kqueue();
    struct kevent wait{};
    EV_SET(&wait, child, EVFILT_PROC, EV_ADD, NOTE_EXIT, 0, nullptr);
    bool running = kevent(queue, &wait, 1, nullptr, 0, nullptr) == 0;
    std::vector<double> cpu, clock;
    while (true) {
        if (running) {
            const timespec quarter{0, 250'000'000};
            struct kevent event{};
            running = kevent(queue, nullptr, 0, &event, 1, &quarter) == 0;
        }
        const Interval r = watch.next();
        std::fprintf(log, "%.3f,%.0f,%.2f,%.0f,%.0f\n", r.time, r.mhz, r.gpu_used, r.cpu, r.gpu);
        if (r.gpu_used >= kGpuUsed && watch.length() > 0.1) {
            cpu.push_back(r.cpu);
            clock.push_back(r.mhz);
        }
        if (!running) break;
    }
    std::fclose(log);
    int status = 0;
    waitpid(child, &status, 0);
    const auto over = std::ranges::count_if(cpu, [](double v) { return v > kLimit; });
    if (cpu.empty()) std::fprintf(stderr, "memwatch: no verdict, the GPU was hardly used\n");
    else std::fprintf(stderr, "memwatch: %s, %.0f MB/s from the CPU (median; highest %.0f; over %.0f in %.0f %% of %zu intervals), GPU clock %.0f MHz (slowest tenth %.0f)\n",
                      over * 20 > std::ssize(cpu) ? "disturbed" : "quiet", at(cpu, 0.5), at(cpu, 1), kLimit, 100.0 * static_cast<double>(over) / static_cast<double>(cpu.size()), cpu.size(), at(clock, 0.5), at(clock, 0.1));
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--beside") return beside();
    if (argc >= 3) return run(argv);
    std::fprintf(stderr, "Memory traffic of the CPU beside a measurement: memwatch LOG COMMAND [ARGUMENT...], or memwatch --beside\n");
    return 125;
}
