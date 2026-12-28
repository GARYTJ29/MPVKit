#pragma once
// Stand-in for Veyra's logger. The bridge has no global log target: each sfg_*
// call installs its session's callback for the calling thread (see LogScope),
// and the ported passes log through it.
#include <functional>
#include <string>
#include <utility>

namespace veyra::log {

using Sink = std::function<void(int level, const std::string&)>;  // sfg_log_level
inline thread_local const Sink* t_sink = nullptr;

class LogScope {
public:
    explicit LogScope(const Sink& sink) : previous_(std::exchange(t_sink, &sink)) {}
    ~LogScope() { t_sink = previous_; }
    LogScope(const LogScope&) = delete;
    LogScope& operator=(const LogScope&) = delete;

private:
    const Sink* previous_;
};

inline void write(int level, const char* tag, const std::string& message)
{
    if (t_sink && *t_sink)
        (*t_sink)(level, std::string(tag) + ": " + message);
}
inline void error(const char* tag, const std::string& m) { write(0, tag, m); }
inline void warn(const char* tag, const std::string& m) { write(1, tag, m); }
// Veyra's info lines are developer detail here.
inline void info(const char* tag, const std::string& m) { write(3, tag, m); }

}  // namespace veyra::log
