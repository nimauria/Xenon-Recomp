#include "process.hpp"
#include <algorithm>
#include <array>
#include <stdexcept>
#include <thread>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif
namespace xenon::launcher_next {
namespace fs = std::filesystem;
namespace {
using Clock = std::chrono::steady_clock;
struct StopState {
  bool requested = false;
  Clock::time_point deadline{};
};
// True when the tree must be killed now.
bool stop_due(const ProcessRequest &request, ProcessOutcome &outcome, StopState &stop,
              Clock::time_point started) {
  if (!stop.requested) {
    const bool cancel = request.cancelled && request.cancelled();
    const bool late = request.timeout.count() && Clock::now() - started >= request.timeout;
    if (!cancel && !late)
      return false;
    outcome.cancelled = cancel;
    outcome.timed_out = !cancel;
    stop.requested = true;
    stop.deadline = Clock::now() + request.stop_grace;
    if (request.request_stop)
      request.request_stop();
  }
  return Clock::now() >= stop.deadline;
}
#ifdef _WIN32
std::wstring wide(const std::string &text) { return fs::u8path(text).wstring(); }
std::wstring quote(const std::wstring &value) {
  std::wstring out = L"\"";
  std::size_t slashes = 0;
  for (const auto c : value) {
    if (c == L'\\') {
      ++slashes;
      continue;
    }
    out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
    out += c;
    slashes = 0;
  }
  out.append(slashes * 2, L'\\');
  return out + L'"';
}
struct Handle {
  HANDLE value = nullptr;
  Handle() = default;
  Handle(const Handle &) = delete;
  Handle &operator=(const Handle &) = delete;
  ~Handle() { reset(); }
  void reset() {
    if (value && value != INVALID_HANDLE_VALUE)
      CloseHandle(value);
    value = nullptr;
  }
};
std::wstring environment_block(const ProcessRequest &request) {
  std::vector<std::wstring> values;
  if (auto *block = GetEnvironmentStringsW()) {
    for (const wchar_t *entry = block; *entry; entry += wcslen(entry) + 1)
      values.emplace_back(entry);
    FreeEnvironmentStringsW(block);
  }
  for (const auto &[name, value] : request.environment) {
    const auto key = wide(name) + L"=";
    std::erase_if(values, [&](const std::wstring &entry) {
      return entry.size() >= key.size() &&
             CompareStringOrdinal(entry.data(), static_cast<int>(key.size()), key.data(),
                                  static_cast<int>(key.size()), TRUE) == CSTR_EQUAL;
    });
    values.push_back(key + wide(value));
  }
  std::wstring result;
  for (const auto &value : values) {
    result += value;
    result += L'\0';
  }
  result += L'\0';
  return result;
}
#endif
} // namespace
std::string utf8_text(std::string_view bytes) {
  std::string out;
  out.reserve(bytes.size());
  for (std::size_t i = 0; i < bytes.size();) {
    const auto first = static_cast<unsigned char>(bytes[i]);
    std::size_t length = first < 0x80 ? 1 : first >= 0xC2 && first < 0xE0 ? 2
                         : first >= 0xE0 && first < 0xF0                   ? 3
                         : first >= 0xF0 && first < 0xF5                   ? 4
                                                                           : 0;
    bool valid = length && i + length <= bytes.size();
    for (std::size_t n = 1; valid && n < length; ++n)
      valid = (static_cast<unsigned char>(bytes[i + n]) & 0xC0) == 0x80;
    if (valid && length > 2) {
      const auto second = static_cast<unsigned char>(bytes[i + 1]);
      valid = !(first == 0xE0 && second < 0xA0) && !(first == 0xED && second > 0x9F) &&
              !(first == 0xF0 && second < 0x90) && !(first == 0xF4 && second > 0x8F);
    }
    if (valid) {
      out.append(bytes.substr(i, length));
      i += length;
    } else {
      out += "\xEF\xBF\xBD";
      ++i;
    }
  }
  return out;
}
std::string display_command(const fs::path &executable, const std::vector<std::string> &arguments) {
  const auto part = [](const std::string &value) {
    if (!value.empty() && value.find_first_of(" \t\r\n\"'&|<>^()$`;*?!#") == std::string::npos)
      return value;
    std::string out = "\"";
    for (const auto c : value) {
      if (c == '"')
        out += '\\';
      out += c;
    }
    return out + "\"";
  };
  const auto utf8 = executable.u8string();
  auto line = part(std::string(utf8.begin(), utf8.end()));
  for (const auto &argument : arguments)
    line += " " + part(argument);
  return line;
}
#ifdef _WIN32
ProcessOutcome run_process(const ProcessRequest &request) {
  SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
  Handle read, write, input, job, process;
  if (!CreatePipe(&read.value, &write.value, &inherit, 1 << 16) ||
      !SetHandleInformation(read.value, HANDLE_FLAG_INHERIT, 0))
    throw std::runtime_error("Could not create the process output pipe");
  input.value = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                            OPEN_EXISTING, 0, nullptr);
  job.value = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (!job.value || !SetInformationJobObject(job.value, JobObjectExtendedLimitInformation,
                                             &limits, sizeof(limits)))
    throw std::runtime_error("Could not create the process group");
  // Only these two handles are inherited; other threads may own inheritable handles.
  HANDLE inherited[2]{write.value, input.value};
  SIZE_T size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
  std::vector<unsigned char> storage(size);
  auto *attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
  if (!InitializeProcThreadAttributeList(attributes, 1, 0, &size) ||
      !UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited,
                                 sizeof(inherited), nullptr, nullptr))
    throw std::runtime_error("Could not prepare the process handles");
  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput = input.value;
  startup.StartupInfo.hStdOutput = write.value;
  startup.StartupInfo.hStdError = write.value;
  startup.lpAttributeList = attributes;
  auto command = quote(request.executable.wstring());
  for (const auto &argument : request.arguments)
    command += L' ' + quote(wide(argument));
  if (command.size() > 32766)
    throw std::runtime_error("The command line is too long for this operating system");
  auto environment = environment_block(request);
  const auto directory = request.working_directory.wstring();
  PROCESS_INFORMATION info{};
  const auto created = CreateProcessW(
      request.executable.c_str(), command.data(), nullptr, nullptr, TRUE,
      CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT |
          EXTENDED_STARTUPINFO_PRESENT,
      environment.data(), directory.empty() ? nullptr : directory.c_str(), &startup.StartupInfo,
      &info);
  DeleteProcThreadAttributeList(attributes);
  if (!created) {
    const auto name = request.executable.filename().u8string();
    throw std::runtime_error("Could not start " + std::string(name.begin(), name.end()) +
                             " (Windows error " + std::to_string(GetLastError()) + ")");
  }
  process.value = info.hProcess;
  Handle thread;
  thread.value = info.hThread;
  if (!AssignProcessToJobObject(job.value, process.value)) {
    TerminateProcess(process.value, 1);
    throw std::runtime_error("Could not contain the new process");
  }
  ResumeThread(thread.value);
  write.reset();
  input.reset();
  ProcessOutcome outcome;
  StopState stop;
  const auto started = Clock::now();
  std::array<char, 8192> buffer{};
  const auto drain = [&] {
    // Bounded per call so a chatty child cannot starve cancellation.
    for (unsigned chunk = 0; chunk < 64; ++chunk) {
      DWORD available = 0, count = 0;
      if (!PeekNamedPipe(read.value, nullptr, 0, nullptr, &available, nullptr) || !available ||
          !ReadFile(read.value, buffer.data(),
                    std::min<DWORD>(available, static_cast<DWORD>(buffer.size())), &count,
                    nullptr) ||
          !count)
        return false;
      if (request.output)
        request.output({buffer.data(), count});
    }
    return true;
  };
  try {
    for (;;) {
      const bool more = drain();
      if (request.poll)
        request.poll();
      if (WaitForSingleObject(process.value, more ? 0 : 20) == WAIT_OBJECT_0)
        break;
      if (stop_due(request, outcome, stop, started)) {
        TerminateJobObject(job.value, 1);
        WaitForSingleObject(process.value, 5000);
        break;
      }
    }
    drain();
  } catch (...) {
    TerminateJobObject(job.value, 1);
    throw;
  }
  DWORD code = 1;
  GetExitCodeProcess(process.value, &code);
  outcome.exit_code = static_cast<int>(code);
  if (request.cancelled && request.cancelled())
    outcome.cancelled = true;
  return outcome; // closing the job object ends any remaining descendants
}
#else
ProcessOutcome run_process(const ProcessRequest &request) {
  std::vector<std::string> values{request.executable.string()};
  values.insert(values.end(), request.arguments.begin(), request.arguments.end());
  std::vector<std::string> environment;
  for (char **entry = environ; *entry; ++entry)
    environment.emplace_back(*entry);
  for (const auto &[name, value] : request.environment) {
    std::erase_if(environment, [&](const auto &entry) { return entry.starts_with(name + "="); });
    environment.push_back(name + "=" + value);
  }
  std::vector<char *> argv, envp;
  for (auto &value : values)
    argv.push_back(value.data());
  argv.push_back(nullptr);
  for (auto &value : environment)
    envp.push_back(value.data());
  envp.push_back(nullptr);
  const auto directory = request.working_directory.string();
  int pipes[2], failure[2];
  if (pipe(pipes) != 0 || pipe(failure) != 0)
    throw std::runtime_error("Could not create the process output pipe");
  for (const int fd : {pipes[0], pipes[1], failure[0], failure[1]})
    fcntl(fd, F_SETFD, FD_CLOEXEC);
  const pid_t child = fork();
  if (child == 0) {
    setpgid(0, 0);
    const int null = open("/dev/null", O_RDONLY);
    if (null >= 0)
      dup2(null, 0);
    dup2(pipes[1], 1);
    dup2(pipes[1], 2);
    if (directory.empty() || chdir(directory.c_str()) == 0)
      execve(argv[0], argv.data(), envp.data());
    const char byte = 1;
    (void)!write(failure[1], &byte, 1);
    _exit(127);
  }
  close(pipes[1]);
  close(failure[1]);
  char byte = 0;
  const bool failed = child < 0 || ::read(failure[0], &byte, 1) == 1;
  close(failure[0]);
  if (failed) {
    close(pipes[0]);
    if (child > 0)
      waitpid(child, nullptr, 0);
    throw std::runtime_error("Could not start " + request.executable.filename().string());
  }
  setpgid(child, child);
  fcntl(pipes[0], F_SETFL, O_NONBLOCK);
  ProcessOutcome outcome;
  StopState stop;
  const auto started = Clock::now();
  std::array<char, 8192> buffer{};
  const auto drain = [&] {
    for (unsigned chunk = 0; chunk < 64; ++chunk) {
      const auto count = ::read(pipes[0], buffer.data(), buffer.size());
      if (count <= 0)
        return false;
      if (request.output)
        request.output({buffer.data(), static_cast<std::size_t>(count)});
    }
    return true;
  };
  int status = 0;
  try {
    for (;;) {
      const bool more = drain();
      if (request.poll)
        request.poll();
      if (waitpid(child, &status, WNOHANG) == child)
        break;
      if (stop_due(request, outcome, stop, started)) {
        kill(-child, SIGKILL);
        waitpid(child, &status, 0);
        break;
      }
      if (!more) {
        pollfd descriptor{pipes[0], POLLIN, 0};
        ::poll(&descriptor, 1, 20);
      }
    }
    drain();
  } catch (...) {
    kill(-child, SIGKILL);
    waitpid(child, &status, 0);
    close(pipes[0]);
    throw;
  }
  kill(-child, SIGKILL); // any remaining descendants
  close(pipes[0]);
  outcome.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
  if (request.cancelled && request.cancelled())
    outcome.cancelled = true;
  return outcome;
}
#endif
} // namespace xenon::launcher_next
