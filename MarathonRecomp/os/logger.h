#pragma once

#include <source_location>

#define LOG_IMPL(type, func, str)       os::logger::Log(str, type, func)
#define LOGF_IMPL(type, func, str, ...) os::logger::Log(fmt::format(str, __VA_ARGS__), type, func)

// Function-specific logging.

#define LOG(str)               LOG_IMPL(os::logger::ELogType::Info, __func__, str)
#define LOG_WARNING(str)       LOG_IMPL(os::logger::ELogType::Warning, __func__, str)
#define LOG_ERROR(str)         LOG_IMPL(os::logger::ELogType::Error, __func__, str)

#if _DEBUG
#define LOG_UTILITY(str)       LOG_IMPL(os::logger::ELogType::Utility, __func__, str)
#else
#define LOG_UTILITY(str)       LOG_IMPL(os::logger::ELogType::Utility, __func__, str)
#endif

#define LOGF(str, ...)         LOGF_IMPL(os::logger::ELogType::Info, __func__, str, __VA_ARGS__)
#define LOGF_WARNING(str, ...) LOGF_IMPL(os::logger::ELogType::Warning, __func__, str, __VA_ARGS__)
#define LOGF_ERROR(str, ...)   LOGF_IMPL(os::logger::ELogType::Error, __func__, str, __VA_ARGS__)

#if _DEBUG
#define LOGF_UTILITY(str, ...) LOGF_IMPL(os::logger::ELogType::Utility, __func__, str, __VA_ARGS__)
#else
#define LOGF_UTILITY(str, ...) LOGF_IMPL(os::logger::ELogType::Utility, __func__, str, __VA_ARGS__)
#endif

// Non-function-specific logging.

#define LOGN(str)               LOG_IMPL(os::logger::ELogType::Info, "*", str)
#define LOGN_WARNING(str)       LOG_IMPL(os::logger::ELogType::Warning, "*", str)
#define LOGN_ERROR(str)         LOG_IMPL(os::logger::ELogType::Error, "*", str)

#if _DEBUG
#define LOGN_UTILITY(str)       LOG_IMPL(os::logger::ELogType::Utility, "*", str)
#else
#define LOGN_UTILITY(str)       LOG_IMPL(os::logger::ELogType::Utility, "*", str)
#endif

#define LOGFN(str, ...)         LOGF_IMPL(os::logger::ELogType::Info, "*", str, __VA_ARGS__)
#define LOGFN_WARNING(str, ...) LOGF_IMPL(os::logger::ELogType::Warning, "*", str, __VA_ARGS__)
#define LOGFN_ERROR(str, ...)   LOGF_IMPL(os::logger::ELogType::Error, "*", str, __VA_ARGS__)

#if _DEBUG
#define LOGFN_UTILITY(str, ...) LOGF_IMPL(os::logger::ELogType::Utility, "*", str, __VA_ARGS__)
#else
#define LOGFN_UTILITY(str, ...) LOGF_IMPL(os::logger::ELogType::Utility, "*", str, __VA_ARGS__)
#endif

namespace os::logger
{
    enum class ELogType
    {
        Info,
        Utility,
        Warning,
        Error
    };

    void Init();
    void Log(const std::string_view str, ELogType type = ELogType::Info, const char* func = nullptr);

    // A file the log is also written to, if open (OpenFile).
    inline FILE* g_file;

    // Creates the file the log is written to, per platform. On Windows, it can
    // be moved aside while it is open, by a game started while this one still
    // runs (App::Restart).
    FILE* OpenLogFile(const std::filesystem::path& path);

    // Writes the log to the file at path too, from now on ([VR] VRDiagnostics).
    inline void OpenFile(const std::filesystem::path& path)
    {
        if (g_file == nullptr)
            g_file = OpenLogFile(path);
    }

    inline void LogToFile(const std::string_view str, const char* func)
    {
        if (g_file == nullptr)
            return;

        if (func)
            fmt::println(g_file, "[{}] {}", func, str);
        else
            fmt::println(g_file, "{}", str);

        fflush(g_file);
    }
}
