#include <os/logger.h>

void os::logger::Init()
{
}

FILE* os::logger::OpenLogFile(const std::filesystem::path& path)
{
    return fopen(path.string().c_str(), "w");
}

void os::logger::Log(const std::string_view str, ELogType type, const char* func)
{
    LogToFile(str, func);

    if (func)
    {
        fmt::println("[{}] {}", func, str);
    }
    else
    {
        fmt::println("{}", str);
    }
}
