#include "platform/child_process.hpp"

#include "base/fs.hpp"
#include "platform/process.hpp"

#if defined(_MSC_VER)
// _wgetenv 的 C4996 只是安全提示；这里只读取进程环境，不涉及缓冲区写入。
#pragma warning(disable : 4996)
#endif

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#if defined(_WIN32)

#include "platform/appcontainer.hpp"
#include "platform/win32_utf8.hpp"

#include <windows.h>

#include <cstdio>

#else

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>

#endif

namespace pi::platform {

#if defined(_WIN32)

namespace {

std::vector<std::wstring> pathext_list() {
  std::vector<std::wstring> extensions;
  const wchar_t* raw = ::_wgetenv(L"PATHEXT");
  if (raw == nullptr) {
    raw = L".COM;.EXE;.BAT;.CMD";
  }
  std::wstring text{raw};
  std::size_t start = 0;
  while (start <= text.size()) {
    const std::size_t end = text.find(L';', start);
    const std::wstring_view part{text.data() + start,
                                 (end == std::wstring::npos ? text.size() : end) - start};
    if (!part.empty()) {
      extensions.emplace_back(part);
    }
    if (end == std::wstring::npos) {
      break;
    }
    start = end + 1;
  }
  return extensions;
}

std::wstring search_executable(std::wstring_view program) {
  const std::wstring text{program};
  const bool has_separator = text.find(L'\\') != std::wstring::npos ||
                             text.find(L'/') != std::wstring::npos;
  const std::wstring_view extension = std::filesystem::path{text}.extension().wstring();

  auto try_search = [&](const std::wstring& candidate) -> std::wstring {
    wchar_t buffer[MAX_PATH * 4] = {};
    const DWORD length =
        ::SearchPathW(nullptr, candidate.c_str(), nullptr, static_cast<DWORD>(std::size(buffer)),
                      buffer, nullptr);
    if (length > 0 && length < std::size(buffer)) {
      return std::wstring{buffer, length};
    }
    return {};
  };

  if (!has_separator && extension.empty()) {
    for (const auto& ext : pathext_list()) {
      if (auto found = try_search(text + ext); !found.empty()) {
        return found;
      }
    }
  }
  if (auto found = try_search(text); !found.empty()) {
    return found;
  }
  if (extension.empty()) {
    for (const auto& ext : pathext_list()) {
      if (auto found = try_search(text + ext); !found.empty()) {
        return found;
      }
    }
  }
  return text;
}

// 按 CommandLineToArgvW 的规则给单个参数加引号。
std::wstring quote_arg(std::wstring_view arg) {
  if (arg.empty()) {
    return L"\"\"";
  }
  bool need_quotes = false;
  for (const wchar_t ch : arg) {
    if (ch == L' ' || ch == L'\t' || ch == L'"') {
      need_quotes = true;
      break;
    }
  }
  if (!need_quotes) {
    return std::wstring{arg};
  }
  std::wstring out;
  out.push_back(L'"');
  std::size_t backslashes = 0;
  for (const wchar_t ch : arg) {
    if (ch == L'\\') {
      ++backslashes;
      continue;
    }
    if (ch == L'"') {
      out.append(backslashes * 2 + 1, L'\\');
      out.push_back(L'"');
      backslashes = 0;
      continue;
    }
    out.append(backslashes, L'\\');
    backslashes = 0;
    out.push_back(ch);
  }
  out.append(backslashes * 2, L'\\');
  out.push_back(L'"');
  return out;
}

bool is_sensitive_wide_name(std::wstring_view name) {
  std::wstring upper{name};
  std::transform(upper.begin(), upper.end(), upper.begin(), ::towupper);
  return upper.find(L"API_KEY") != std::wstring::npos ||
         upper.find(L"APIKEY") != std::wstring::npos ||
         upper.find(L"TOKEN") != std::wstring::npos ||
         upper.find(L"SECRET") != std::wstring::npos ||
         upper.find(L"PASSWORD") != std::wstring::npos ||
         upper.find(L"CREDENTIAL") != std::wstring::npos ||
         upper.find(L"PRIVATE_KEY") != std::wstring::npos || upper == L"AWS_ACCESS_KEY_ID";
}

std::wstring build_environment(const SpawnOptions& options) {
  std::vector<std::pair<std::wstring, std::wstring>> overrides;
  for (const auto& [key, value] : options.env) {
    overrides.emplace_back(detail::to_wide(key), detail::to_wide(value));
  }

  std::vector<std::wstring> entries;
  wchar_t* block = ::GetEnvironmentStringsW();
  if (block != nullptr) {
    for (const wchar_t* entry = block; *entry != L'\0'; entry += std::wcslen(entry) + 1) {
      const std::wstring_view view{entry};
      const auto eq = view.find(L'=');
      const std::wstring_view name = eq == std::wstring_view::npos ? view : view.substr(0, eq);
      if (options.scrub_sensitive_env && !name.empty() && is_sensitive_wide_name(name)) {
        continue;
      }
      bool replaced = false;
      for (const auto& [key, value] : overrides) {
        if (name.size() == key.size() &&
            std::equal(name.begin(), name.end(), key.begin(), [](wchar_t a, wchar_t b) {
              return ::towupper(a) == ::towupper(b);
            })) {
          entries.push_back(key + L"=" + value);
          replaced = true;
          break;
        }
      }
      if (!replaced) {
        entries.emplace_back(view);
      }
    }
    ::FreeEnvironmentStringsW(block);
  }
  // 父进程里不存在的变量也要注入（MCP/插件配置的 env 常是新增项）。
  for (const auto& [key, value] : overrides) {
    bool present = false;
    for (const auto& entry : entries) {
      if (entry.size() > key.size() && entry[key.size()] == L'=' &&
          std::equal(key.begin(), key.end(), entry.begin(), [](wchar_t a, wchar_t b) {
            return ::towupper(a) == ::towupper(b);
          })) {
        present = true;
        break;
      }
    }
    if (!present) {
      entries.push_back(key + L"=" + value);
    }
  }

  std::wstring out;
  for (const auto& entry : entries) {
    out.append(entry);
    out.push_back(L'\0');
  }
  out.push_back(L'\0');
  return out;
}

class Win32Child final : public ChildProcess {
public:
  ~Win32Child() override {
    if (!exited_) {
      kill_tree();
      wait();
    }
    close_handles();
  }

  std::optional<std::size_t> read_some(char* buffer, std::size_t size, int timeout_ms) override {
    if (out_ == nullptr || size == 0) {
      return std::size_t{0};
    }
    const ULONGLONG deadline =
        timeout_ms < 0 ? 0 : ::GetTickCount64() + static_cast<ULONGLONG>(timeout_ms);
    for (;;) {
      DWORD available = 0;
      if (::PeekNamedPipe(out_, nullptr, 0, nullptr, &available, nullptr) == 0) {
        return std::size_t{0}; // broken pipe / closed
      }
      if (available > 0) {
        DWORD read = 0;
        const DWORD want = static_cast<DWORD>(std::min<std::size_t>(size, available));
        if (::ReadFile(out_, buffer, want, &read, nullptr) == 0) {
          const DWORD error = ::GetLastError();
          if (error == ERROR_BROKEN_PIPE || error == ERROR_HANDLE_EOF) {
            return std::size_t{0};
          }
          return std::nullopt;
        }
        return static_cast<std::size_t>(read);
      }
      // 进程已退出且管道为空：再探一次，此时通常已 broken。
      if (try_wait().has_value()) {
        if (::PeekNamedPipe(out_, nullptr, 0, nullptr, &available, nullptr) == 0 ||
            available == 0) {
          return std::size_t{0};
        }
        continue;
      }
      if (timeout_ms >= 0 && ::GetTickCount64() >= deadline) {
        return std::nullopt;
      }
      const DWORD wait = timeout_ms < 0 ? 100 : static_cast<DWORD>(
                                                 std::min<ULONGLONG>(50, deadline - ::GetTickCount64()));
      ::WaitForSingleObject(process_, wait == 0 ? 1 : wait);
    }
  }

  bool write_all(std::string_view bytes, int /*timeout_ms*/) override {
    if (in_ == nullptr) {
      return false;
    }
    std::size_t offset = 0;
    while (offset < bytes.size()) {
      DWORD written = 0;
      const DWORD chunk = static_cast<DWORD>(
          std::min<std::size_t>(bytes.size() - offset, 64 * 1024));
      if (::WriteFile(in_, bytes.data() + offset, chunk, &written, nullptr) == 0) {
        const DWORD error = ::GetLastError();
        if (error == ERROR_NO_DATA || error == ERROR_BROKEN_PIPE) {
          return false;
        }
        return false;
      }
      offset += written;
    }
    return true;
  }

  void close_stdin() override {
    if (in_ != nullptr) {
      ::CloseHandle(in_);
      in_ = nullptr;
    }
  }

  std::optional<int> try_wait() override {
    if (exited_) {
      return exit_code_;
    }
    if (::WaitForSingleObject(process_, 0) != WAIT_OBJECT_0) {
      return std::nullopt;
    }
    DWORD code = 0;
    ::GetExitCodeProcess(process_, &code);
    exit_code_ = static_cast<int>(code);
    exited_ = true;
    return exit_code_;
  }

  int wait() override {
    if (!exited_) {
      ::WaitForSingleObject(process_, INFINITE);
      DWORD code = 0;
      ::GetExitCodeProcess(process_, &code);
      exit_code_ = static_cast<int>(code);
      exited_ = true;
    }
    return exit_code_;
  }

  void terminate() override {
    if (!exited_ && process_ != nullptr) {
      ::TerminateProcess(process_, 1);
    }
  }

  void kill_tree() override {
    if (!exited_ && job_ != nullptr) {
      ::TerminateJobObject(job_, 1);
    }
    terminate();
  }

  [[nodiscard]] int process_id() const override { return process_id_; }

  void adopt(HANDLE process, HANDLE job, HANDLE in, HANDLE out, HANDLE err, int pid) {
    process_ = process;
    job_ = job;
    in_ = in;
    out_ = out;
    err_ = err;
    process_id_ = pid;
  }

private:
  void close_handles() {
    for (HANDLE* handle : {&in_, &out_, &err_}) {
      if (*handle != nullptr) {
        ::CloseHandle(*handle);
        *handle = nullptr;
      }
    }
    if (job_ != nullptr) {
      ::CloseHandle(job_);
      job_ = nullptr;
    }
    if (process_ != nullptr) {
      ::CloseHandle(process_);
      process_ = nullptr;
    }
  }

  HANDLE process_ = nullptr;
  HANDLE job_ = nullptr;
  HANDLE in_ = nullptr;
  HANDLE out_ = nullptr;
  HANDLE err_ = nullptr;
  int process_id_ = 0;
  int exit_code_ = -1;
  bool exited_ = false;
};

} // namespace

Result<std::unique_ptr<ChildProcess>> ChildProcess::spawn(const SpawnOptions& options) {
  if (options.program.empty()) {
    return fail("子进程可执行文件为空");
  }

  const std::wstring requested = options.program.wstring();
  std::wstring executable = search_executable(requested);
  std::vector<std::wstring> args;
  args.reserve(options.args.size() + 1);
  for (const auto& arg : options.args) {
    args.push_back(detail::to_wide(arg));
  }

  const std::wstring extension = std::filesystem::path{executable}.extension().wstring();
  const bool is_batch = _wcsicmp(extension.c_str(), L".cmd") == 0 ||
                        _wcsicmp(extension.c_str(), L".bat") == 0;

  std::wstring command_line;
  if (is_batch) {
    const wchar_t* comspec = ::_wgetenv(L"ComSpec");
    const std::wstring shell = comspec != nullptr ? comspec : L"cmd.exe";
    std::wstring inner = quote_arg(executable);
    for (const auto& arg : args) {
      inner += L' ';
      inner += quote_arg(arg);
    }
    command_line = quote_arg(shell) + L" /d /s /c \"" + inner + L"\"";
    executable = shell;
  } else {
    command_line = quote_arg(executable);
    for (const auto& arg : args) {
      command_line += L' ';
      command_line += quote_arg(arg);
    }
  }

  if (options.inherit_io) {
    const std::wstring environment = build_environment(options);
    const std::wstring cwd = options.cwd ? options.cwd->wstring() : std::wstring{};
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    DWORD flags = CREATE_UNICODE_ENVIRONMENT;
    if (options.new_process_group) {
      flags |= CREATE_NEW_PROCESS_GROUP;
    }
    PROCESS_INFORMATION info{};
    if (::CreateProcessW(executable.c_str(), command_line.data(), nullptr, nullptr, FALSE, flags,
                         const_cast<wchar_t*>(environment.c_str()),
                         options.cwd ? cwd.c_str() : nullptr, &startup, &info) == 0) {
      return fail("无法启动子进程 " + detail::from_wide(requested) + ": " +
                  std::to_string(::GetLastError()));
    }
    ::CloseHandle(info.hThread);
    auto child = std::make_unique<Win32Child>();
    child->adopt(info.hProcess, nullptr, nullptr, nullptr, nullptr,
                 static_cast<int>(info.dwProcessId));
    return std::unique_ptr<ChildProcess>{std::move(child)};
  }

  SECURITY_ATTRIBUTES attrs{};
  attrs.nLength = sizeof(attrs);
  attrs.bInheritHandle = TRUE;
  attrs.lpSecurityDescriptor = nullptr;

  HANDLE in_read = nullptr;
  HANDLE in_write = nullptr;
  HANDLE out_read = nullptr;
  HANDLE out_write = nullptr;
  HANDLE err_read = nullptr;
  HANDLE err_write = nullptr;
  if (::CreatePipe(&in_read, &in_write, &attrs, 0) == 0 ||
      ::CreatePipe(&out_read, &out_write, &attrs, 0) == 0 ||
      (!options.merge_stderr && ::CreatePipe(&err_read, &err_write, &attrs, 0) == 0)) {
    const DWORD error = ::GetLastError();
    for (HANDLE handle : {in_read, in_write, out_read, out_write, err_read, err_write}) {
      if (handle != nullptr) {
        ::CloseHandle(handle);
      }
    }
    return fail("创建管道失败: " + std::to_string(error));
  }
  ::SetHandleInformation(in_write, HANDLE_FLAG_INHERIT, 0);
  ::SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);
  if (err_read != nullptr) {
    ::SetHandleInformation(err_read, HANDLE_FLAG_INHERIT, 0);
  }

  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput = in_read;
  startup.StartupInfo.hStdOutput = out_write;
  startup.StartupInfo.hStdError = options.merge_stderr ? out_write : err_write;

  HANDLE inherited[3] = {in_read, out_write, nullptr};
  DWORD inherited_count = 2;
  if (!options.merge_stderr) {
    inherited[2] = err_write;
    inherited_count = 3;
  }
  const SIZE_T inherited_bytes = sizeof(HANDLE) * inherited_count;
  std::unique_ptr<AppContainer> appcontainer;
  if (options.sandbox_root) {
    auto created = AppContainer::create(*options.sandbox_root, options.read_roots);
    if (!created) {
      for (HANDLE handle : {in_read, in_write, out_read, out_write, err_read, err_write}) {
        if (handle != nullptr) {
          ::CloseHandle(handle);
        }
      }
      return fail("创建 AppContainer 沙箱失败: " + created.error().message);
    }
    appcontainer = std::move(*created);
  }

  SECURITY_CAPABILITIES security_capabilities{};
  security_capabilities.AppContainerSid = appcontainer ? appcontainer->sid() : nullptr;
  security_capabilities.Capabilities = appcontainer
                                           ? static_cast<PSID_AND_ATTRIBUTES>(
                                                 appcontainer->capabilities())
                                           : nullptr;
  security_capabilities.CapabilityCount =
      appcontainer ? appcontainer->capability_count() : 0;
  const DWORD attribute_count = appcontainer ? 2 : 1;

  SIZE_T attribute_size = 0;
  ::InitializeProcThreadAttributeList(nullptr, attribute_count, 0, &attribute_size);
  std::vector<char> attribute_buffer(attribute_size);
  startup.lpAttributeList =
      reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attribute_buffer.data());
  bool attributes_ready =
      ::InitializeProcThreadAttributeList(startup.lpAttributeList, attribute_count, 0,
                                          &attribute_size) != 0 &&
      ::UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                  inherited, inherited_bytes, nullptr, nullptr) != 0;
  if (attributes_ready && appcontainer) {
    attributes_ready =
        ::UpdateProcThreadAttribute(startup.lpAttributeList, 0,
                                    PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES,
                                    &security_capabilities, sizeof(security_capabilities), nullptr,
                                    nullptr) != 0;
  }
  if (!attributes_ready) {
    ::DeleteProcThreadAttributeList(startup.lpAttributeList);
    for (HANDLE handle : {in_read, in_write, out_read, out_write, err_read, err_write}) {
      if (handle != nullptr) {
        ::CloseHandle(handle);
      }
    }
    return fail("准备子进程句柄失败: " + std::to_string(::GetLastError()));
  }

  const std::wstring environment = build_environment(options);
  const std::wstring cwd = options.cwd ? options.cwd->wstring() : std::wstring{};

  DWORD flags = EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT;
  if (options.new_process_group) {
    flags |= CREATE_NEW_PROCESS_GROUP;
  }

  PROCESS_INFORMATION info{};
  const BOOL created = ::CreateProcessW(
      executable.c_str(), command_line.data(), nullptr, nullptr, TRUE, flags,
      const_cast<wchar_t*>(environment.c_str()), options.cwd ? cwd.c_str() : nullptr,
      &startup.StartupInfo, &info);

  ::DeleteProcThreadAttributeList(startup.lpAttributeList);
  ::CloseHandle(in_read);
  ::CloseHandle(out_write);
  if (err_write != nullptr) {
    ::CloseHandle(err_write);
  }

  if (created == 0) {
    const DWORD error = ::GetLastError();
    for (HANDLE handle : {in_write, out_read, err_read}) {
      if (handle != nullptr) {
        ::CloseHandle(handle);
      }
    }
    return fail("无法启动子进程 " + detail::from_wide(requested) + ": " +
                std::to_string(error));
  }

  HANDLE job = nullptr;
  if (options.new_process_group) {
    job = ::CreateJobObjectW(nullptr, nullptr);
    if (job != nullptr) {
      JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
      limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
      if (::SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits,
                                    sizeof(limits)) == 0 ||
          ::AssignProcessToJobObject(job, info.hProcess) == 0) {
        ::CloseHandle(job);
        job = nullptr;
      }
    }
  }

  ::CloseHandle(info.hThread);
  auto child = std::make_unique<Win32Child>();
  child->adopt(info.hProcess, job, in_write, out_read, err_read,
               static_cast<int>(info.dwProcessId));
  return std::unique_ptr<ChildProcess>{std::move(child)};
}

ShellConfig sandbox_shell() {
  // PowerShell 在 AppContainer 里拿不到初始工作目录（父目录无 traverse 权限），
  // 会把 cwd 退回 C:\；cmd 能沿用 CreateProcess 的 cwd，因此沙箱后端使用 cmd。
  ShellConfig config;
  const wchar_t* comspec = ::_wgetenv(L"ComSpec");
  config.program = std::filesystem::path{comspec != nullptr ? comspec : L"cmd.exe"};
  config.args = {"/d", "/s", "/c"};
  config.display_name = "cmd";
  return config;
}

ShellConfig default_shell() {
  for (const wchar_t* name : {L"pwsh.exe", L"powershell.exe"}) {
    wchar_t buffer[MAX_PATH * 4] = {};
    const DWORD length =
        ::SearchPathW(nullptr, name, nullptr, static_cast<DWORD>(std::size(buffer)), buffer,
                      nullptr);
    if (length > 0 && length < std::size(buffer)) {
      ShellConfig config;
      config.program = std::filesystem::path{std::wstring{buffer, length}};
      config.args = {"-NoProfile", "-Command"};
      config.display_name = detail::from_wide(name);
      if (config.display_name.ends_with(".exe")) {
        config.display_name.resize(config.display_name.size() - 4);
      }
      return config;
    }
  }
  ShellConfig config;
  const wchar_t* comspec = ::_wgetenv(L"ComSpec");
  config.program = std::filesystem::path{comspec != nullptr ? comspec : L"cmd.exe"};
  config.args = {"/d", "/s", "/c"};
  config.display_name = "cmd";
  return config;
}

#else // POSIX

namespace {

class PosixChild final : public ChildProcess {
public:
  ~PosixChild() override {
    if (!exited_) {
      kill_tree();
      wait();
    }
    close_fds();
  }

  std::optional<std::size_t> read_some(char* buffer, std::size_t size, int timeout_ms) override {
    if (out_fd_ < 0 || size == 0) {
      return std::size_t{0};
    }
    pollfd pfd{out_fd_, POLLIN, 0};
    const int ready = ::poll(&pfd, 1, timeout_ms);
    if (ready == 0) {
      return std::nullopt;
    }
    if (ready < 0) {
      if (errno == EINTR) {
        return std::nullopt;
      }
      return std::size_t{0};
    }
    const ssize_t n = ::read(out_fd_, buffer, size);
    if (n > 0) {
      return static_cast<std::size_t>(n);
    }
    if (n == 0) {
      return std::size_t{0};
    }
    if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
      return std::nullopt;
    }
    return std::size_t{0};
  }

  bool write_all(std::string_view bytes, int timeout_ms) override {
    if (in_fd_ < 0) {
      return false;
    }
    std::size_t offset = 0;
    while (offset < bytes.size()) {
      pollfd pfd{in_fd_, POLLOUT, 0};
      const int ready = ::poll(&pfd, 1, timeout_ms);
      if (ready <= 0) {
        return false;
      }
      const ssize_t n = ::write(in_fd_, bytes.data() + offset, bytes.size() - offset);
      if (n < 0) {
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
          continue;
        }
        return false;
      }
      offset += static_cast<std::size_t>(n);
    }
    return true;
  }

  void close_stdin() override {
    if (in_fd_ >= 0) {
      ::close(in_fd_);
      in_fd_ = -1;
    }
  }

  std::optional<int> try_wait() override {
    if (exited_) {
      return exit_code_;
    }
    int status = 0;
    const pid_t waited = ::waitpid(pid_, &status, WNOHANG);
    if (waited == pid_) {
      finish(status);
    }
    return exited_ ? std::optional<int>{exit_code_} : std::nullopt;
  }

  int wait() override {
    if (!exited_) {
      int status = 0;
      while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
      }
      finish(status);
    }
    return exit_code_;
  }

  void terminate() override {
    if (!exited_ && pid_ > 0) {
      ::kill(pid_, SIGTERM);
    }
  }

  void kill_tree() override {
    if (!exited_ && pid_ > 0) {
      ::kill(-pid_, SIGKILL);
      ::kill(pid_, SIGKILL);
    }
  }

  [[nodiscard]] int process_id() const override { return pid_; }

  void adopt(pid_t pid, int in_fd, int out_fd) {
    pid_ = pid;
    in_fd_ = in_fd;
    out_fd_ = out_fd;
  }

private:
  void finish(int status) {
    exited_ = true;
    exit_code_ = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  }

  void close_fds() {
    if (in_fd_ >= 0) {
      ::close(in_fd_);
      in_fd_ = -1;
    }
    if (out_fd_ >= 0) {
      ::close(out_fd_);
      out_fd_ = -1;
    }
  }

  pid_t pid_ = -1;
  int in_fd_ = -1;
  int out_fd_ = -1;
  int exit_code_ = -1;
  bool exited_ = false;
};

void set_nonblocking(int fd) {
  const int flags = ::fcntl(fd, F_GETFL, 0);
  if (flags >= 0) {
    (void)::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  }
}

} // namespace

Result<std::unique_ptr<ChildProcess>> ChildProcess::spawn(const SpawnOptions& options) {
  if (options.program.empty()) {
    return fail("子进程可执行文件为空");
  }

  const bool use_pipes = !options.inherit_io;
  int in_pipe[2] = {-1, -1};
  int out_pipe[2] = {-1, -1};
  if (use_pipes && (::pipe(in_pipe) != 0 || ::pipe(out_pipe) != 0)) {
    return fail(std::string{"创建管道失败: "} + std::strerror(errno));
  }

  std::vector<std::string> argv_storage;
  argv_storage.push_back(pi::fs::to_utf8(options.program));
  for (const auto& arg : options.args) {
    argv_storage.push_back(arg);
  }
  std::vector<char*> argv;
  argv.reserve(argv_storage.size() + 1);
  for (auto& arg : argv_storage) {
    argv.push_back(arg.data());
  }
  argv.push_back(nullptr);

  const std::string cwd = options.cwd ? pi::fs::to_utf8(*options.cwd) : std::string{};

  const pid_t pid = ::fork();
  if (pid < 0) {
    ::close(in_pipe[0]);
    ::close(in_pipe[1]);
    ::close(out_pipe[0]);
    ::close(out_pipe[1]);
    return fail(std::string{"fork 失败: "} + std::strerror(errno));
  }

  if (pid == 0) {
    if (options.new_process_group) {
      ::setsid();
    }
    if (!cwd.empty() && ::chdir(cwd.c_str()) != 0) {
      _exit(126);
    }
    if (use_pipes) {
      ::dup2(in_pipe[0], STDIN_FILENO);
      ::dup2(out_pipe[1], STDOUT_FILENO);
      if (options.merge_stderr) {
        ::dup2(out_pipe[1], STDERR_FILENO);
      }
      ::close(in_pipe[0]);
      ::close(in_pipe[1]);
      ::close(out_pipe[0]);
      ::close(out_pipe[1]);
      close_inherited_fds();
    }
    if (options.scrub_sensitive_env) {
      scrub_sensitive_env();
    }
    for (const auto& [key, value] : options.env) {
      ::setenv(key.c_str(), value.c_str(), 1);
    }
    if (options.pre_exec) {
      const auto applied = options.pre_exec();
      if (!applied) {
        const std::string message = "sandbox: " + applied.error().message + "\n";
        const ssize_t ignored = ::write(STDERR_FILENO, message.data(), message.size());
        (void)ignored;
        _exit(126);
      }
    }
    ::execvp(options.program.c_str(), argv.data());
    _exit(127);
  }

  if (use_pipes) {
    ::close(in_pipe[0]);
    ::close(out_pipe[1]);
    set_nonblocking(in_pipe[1]);
    set_nonblocking(out_pipe[0]);
  } else {
    ::close(in_pipe[0]);
    ::close(in_pipe[1]);
    ::close(out_pipe[0]);
    ::close(out_pipe[1]);
  }

  auto child = std::make_unique<PosixChild>();
  child->adopt(pid, use_pipes ? in_pipe[1] : -1, use_pipes ? out_pipe[0] : -1);
  return std::unique_ptr<ChildProcess>{std::move(child)};
}

ShellConfig sandbox_shell() { return default_shell(); }

ShellConfig default_shell() {
  ShellConfig config;
  config.program = "/bin/bash";
  config.args = {"-c"};
  config.display_name = "bash";
  return config;
}

#endif

SpawnOptions shell_spawn_options(std::string command, std::optional<std::filesystem::path> cwd,
                                 bool merge_stderr) {
  const ShellConfig shell = default_shell();
  SpawnOptions options;
  options.program = shell.program;
  options.args = shell.args;
  options.args.push_back(std::move(command));
  options.cwd = std::move(cwd);
  options.merge_stderr = merge_stderr;
  options.new_process_group = true;
  return options;
}


std::string shell_quote(std::string_view text) {
  const ShellConfig shell = default_shell();
  const bool powershell = shell.display_name == "pwsh" || shell.display_name == "powershell";
  std::string out;
#if defined(_WIN32)
  if (powershell) {
    // PowerShell：单引号字符串，内部单引号写两遍。
    out.push_back('\'');
    for (const char ch : text) {
      out.push_back(ch);
      if (ch == '\'') {
        out.push_back('\'');
      }
    }
    out.push_back('\'');
    return out;
  }
  // cmd.exe：双引号，内部双引号反斜杠转义。
  out.push_back('"');
  for (const char ch : text) {
    if (ch == '"') {
      out.push_back('\\');
    }
    out.push_back(ch);
  }
  out.push_back('"');
  return out;
#else
  (void)powershell;
  out.push_back('\'');
  for (const char ch : text) {
    if (ch == '\'') {
      out += "'\\''";
    } else {
      out.push_back(ch);
    }
  }
  out.push_back('\'');
  return out;
#endif
}

std::string
shell_env_prefix(const std::vector<std::pair<std::string, std::string>>& env) {
  if (env.empty()) {
    return {};
  }
  const ShellConfig shell = default_shell();
  const bool powershell = shell.display_name == "pwsh" || shell.display_name == "powershell";
  std::string out;
#if defined(_WIN32)
  if (powershell) {
    for (const auto& [key, value] : env) {
      out += "$env:" + key + "=" + shell_quote(value) + "; ";
    }
    return out;
  }
  for (const auto& [key, value] : env) {
    std::string text = key + "=" + value;
    std::string escaped;
    for (const char ch : text) {
      if (ch == '"') {
        escaped.push_back('\\');
      }
      escaped.push_back(ch);
    }
    out += "set \"" + escaped + "\" && ";
  }
  return out;
#else
  (void)powershell;
  out = "env";
  for (const auto& [key, value] : env) {
    out += " " + key + "=" + shell_quote(value);
  }
  out.push_back(' ');
  return out;
#endif
}

std::string shell_env_command(const std::vector<std::pair<std::string, std::string>>& env,
                              std::string_view command) {
  if (env.empty()) {
    return std::string{command};
  }
  std::string prefix = shell_env_prefix(env);
#if defined(_WIN32)
  return prefix + std::string{command};
#else
  return prefix + "/bin/bash -c " + shell_quote(command);
#endif
}

Result<int> run_shell_command(std::string_view command, bool inherit_io) {
  SpawnOptions options = shell_spawn_options(std::string{command});
  options.inherit_io = inherit_io;
  auto spawned = ChildProcess::spawn(options);
  if (!spawned) {
    return fail(spawned.error().message);
  }
  return (*spawned)->wait();
}

} // namespace pi::platform
