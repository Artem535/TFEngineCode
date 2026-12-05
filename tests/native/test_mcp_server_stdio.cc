// End-to-end stdio test for the PhoenixMcp-backed `tfe-code serve [--mcp]` server.
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <rfl/json.hpp>

#include "mcp_server.h"
#include "workspace.h"

namespace fs = std::filesystem;

namespace {

int OpenPipe(int fds[2]) {
#if defined(_WIN32)
  return _pipe(fds, 64 * 1024, _O_BINARY);
#else
  return pipe(fds);
#endif
}

void CloseFd(int fd) {
  if (fd < 0) return;
#if defined(_WIN32)
  _close(fd);
#else
  close(fd);
#endif
}

int WriteFd(int fd, const char* data, size_t size) {
#if defined(_WIN32)
  return _write(fd, data, static_cast<unsigned int>(size));
#else
  return static_cast<int>(::write(fd, data, size));
#endif
}

int ReadFd(int fd, char* data, size_t size) {
#if defined(_WIN32)
  return _read(fd, data, static_cast<unsigned int>(size));
#else
  return static_cast<int>(::read(fd, data, size));
#endif
}

// PhoenixMcp's Windows stdio transport reads std::cin / writes std::cout and
// ignores the explicit descriptors. Point CRT descriptors 0 and 1 at the pipes
// for the server thread, then restore the test's own streams afterwards.
struct StdioRedirect {
#if defined(_WIN32)
  int saved_in = -1;
  int saved_out = -1;
  bool active = false;
#endif
};

void RedirectStdioToPipes(int input_read, int output_write, StdioRedirect& state) {
#if defined(_WIN32)
  state.saved_in = _dup(0);
  state.saved_out = _dup(1);
  _dup2(input_read, 0);
  _dup2(output_write, 1);
  state.active = true;
#else
  (void)input_read;
  (void)output_write;
  (void)state;
#endif
}

void RestoreStdio(StdioRedirect& state) {
#if defined(_WIN32)
  if (!state.active) return;
  _dup2(state.saved_in, 0);
  _dup2(state.saved_out, 1);
  _close(state.saved_in);
  _close(state.saved_out);
  state.active = false;
#else
  (void)state;
#endif
}

void Expect(bool condition, const std::string& message) {
  if (!condition) throw std::runtime_error(message);
}

void WriteFile(const fs::path& path, const std::string& content) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out << content;
}

std::string ReadFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}

void SendLine(int fd, const std::string& json_line) {
  const std::string payload = json_line + "\n";
  const char* ptr = payload.data();
  size_t remaining = payload.size();
  while (remaining > 0) {
    const int n = WriteFd(fd, ptr, remaining);
    Expect(n > 0, "Failed to write to MCP server input pipe");
    ptr += n;
    remaining -= static_cast<size_t>(n);
  }
}

std::string ReadLine(int fd) {
  std::string line;
  char character = '\0';
  while (true) {
    const int len = ReadFd(fd, &character, 1);
    if (len == 0) {
      throw std::runtime_error("Unexpected EOF reading from MCP server output pipe");
    }
    if (len < 0) {
#if !defined(_WIN32)
      if (errno == EINTR) continue;
#endif
      throw std::runtime_error("Failed to read from MCP server output pipe");
    }
    if (character == '\n') break;
    line.push_back(character);
  }
  while (!line.empty() && line.back() == '\r') line.pop_back();
  return line;
}

#if defined(_WIN32)
struct ServerProcess {
  int in_fd = -1;
  int out_fd = -1;
  void* process = nullptr;
};

// PhoenixMcp's Windows transport reads std::cin / writes std::cout, so an
// in-process descriptor redirect is unreliable under ctest. Spawn the real CLI
// with explicit inherited pipe handles instead.
ServerProcess StartServer(const fs::path& root, const fs::path& binary) {
  SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
  HANDLE child_in = nullptr;
  HANDLE parent_in = nullptr;
  HANDLE parent_out = nullptr;
  HANDLE child_out = nullptr;
  if (!CreatePipe(&child_in, &parent_in, &inheritable, 0) ||
      !CreatePipe(&parent_out, &child_out, &inheritable, 0)) {
    throw std::runtime_error("Cannot create MCP server pipes");
  }
  SetHandleInformation(parent_in, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(parent_out, HANDLE_FLAG_INHERIT, 0);
  const HANDLE sink =
      CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                  &inheritable, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = child_in;
  startup.hStdOutput = child_out;
  startup.hStdError = sink;
  std::wstring command = L"\"" + binary.wstring() + L"\" serve --mcp";
  const std::wstring directory = root.wstring();
  PROCESS_INFORMATION process{};
  const BOOL started = CreateProcessW(binary.c_str(), command.data(), nullptr, nullptr,
                                      TRUE, 0, nullptr, directory.c_str(), &startup,
                                      &process);
  CloseHandle(child_in);
  CloseHandle(child_out);
  if (sink != INVALID_HANDLE_VALUE) CloseHandle(sink);
  if (!started) throw std::runtime_error("Cannot start " + binary.string());
  CloseHandle(process.hThread);

  ServerProcess server;
  server.in_fd = _open_osfhandle(reinterpret_cast<std::intptr_t>(parent_in), _O_BINARY);
  server.out_fd = _open_osfhandle(reinterpret_cast<std::intptr_t>(parent_out), _O_BINARY);
  server.process = process.hProcess;
  if (server.in_fd < 0 || server.out_fd < 0) {
    throw std::runtime_error("Cannot wrap MCP server pipes");
  }
  return server;
}

int FinishServer(ServerProcess& server) {
  if (server.in_fd >= 0) {
    CloseFd(server.in_fd);  // EOF so the server loop returns
    server.in_fd = -1;
  }
  DWORD status = 0;
  if (WaitForSingleObject(server.process, 120000) == WAIT_TIMEOUT) {
    TerminateProcess(server.process, 124);
    WaitForSingleObject(server.process, 5000);
  }
  GetExitCodeProcess(server.process, &status);
  CloseHandle(server.process);
  server.process = nullptr;
  if (server.out_fd >= 0) {
    CloseFd(server.out_fd);
    server.out_fd = -1;
  }
  return static_cast<int>(status);
}
#endif

}  // namespace

int main() {
  int in_pipe[2] = {-1, -1};
  int out_pipe[2] = {-1, -1};
  std::thread server_thread;
  int reader = -1;
  int server_exit_code = -1;
  StdioRedirect redirect;
#if defined(_WIN32)
  const char* env_binary = std::getenv("TFE_CODE_NATIVE");
  const fs::path binary = env_binary ? fs::path(env_binary)
                                     : fs::current_path() / "tfe-code.exe";
  ServerProcess server_process;
#endif
  auto cleanup = [&]() {
    CloseFd(in_pipe[1]);
    in_pipe[1] = -1;
    CloseFd(in_pipe[0]);
    in_pipe[0] = -1;
    if (server_thread.joinable()) {
      server_thread.join();
    }
#if defined(_WIN32)
    if (server_process.process != nullptr) {
      server_exit_code = FinishServer(server_process);
    }
#endif
    RestoreStdio(redirect);
    CloseFd(out_pipe[0]);
    out_pipe[0] = -1;
    CloseFd(out_pipe[1]);
    out_pipe[1] = -1;
    reader = -1;
  };

  auto start_session = [&](const fs::path& session_root,
                           tfe::code::Workspace& workspace) {
    (void)session_root;
#if defined(_WIN32)
    (void)workspace;
    server_process = StartServer(session_root, binary);
    // The session read/write fds now belong to in_pipe/out_pipe; cleanup()
    // closes them so FinishServer only waits.
    in_pipe[1] = server_process.in_fd;
    server_process.in_fd = -1;
    out_pipe[0] = server_process.out_fd;
    server_process.out_fd = -1;
    reader = out_pipe[0];
#else
    Expect(OpenPipe(in_pipe) == 0, "pipe(in_pipe) failed");
    Expect(OpenPipe(out_pipe) == 0, "pipe(out_pipe) failed");
    RedirectStdioToPipes(in_pipe[0], out_pipe[1], redirect);
    server_thread = std::thread([&]() {
      server_exit_code = tfe::code::RunMcpServer(workspace, in_pipe[0], out_pipe[1]);
      CloseFd(out_pipe[1]);
      out_pipe[1] = -1;
    });
    reader = out_pipe[0];
#endif
  };

  try {
    const fs::path root = fs::temp_directory_path() / "tfe-code-mcp-server-test";
    fs::remove_all(root);
    fs::create_directories(root);
    WriteFile(root / "demo.py",
              "def greet(name: str) -> str:\n"
              "    return \"hello\"\n");

    tfe::code::Workspace workspace(root);
    start_session(root, workspace);

    // 1. initialize
    SendLine(in_pipe[1],
             R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"tfe-test","version":"1.0.0"}}})");
    const std::string init_resp = ReadLine(reader);
    Expect(init_resp.find("\"protocolVersion\"") != std::string::npos,
           "initialize response missing protocolVersion: " + init_resp);
    Expect(init_resp.find("\"tfe-code\"") != std::string::npos,
           "initialize response missing serverInfo.name tfe-code: " + init_resp);

    // 2. notifications/initialized
    SendLine(in_pipe[1], R"({"jsonrpc":"2.0","method":"notifications/initialized"})");

    // 3. tools/list
    SendLine(in_pipe[1], R"({"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}})");
    const std::string list_resp = ReadLine(reader);
    for (const char* tool_name : {"tfe_import", "tfe_context", "tfe_outline", "tfe_search",
                                  "tfe_show", "tfe_apply", "tfe_sync", "tfe_ls",
                                  "tfe_prepare_batch", "tfe_add_role", "tfe_move_role",
                                  "tfe_delete_role", "tfe_stats"}) {
      Expect(list_resp.find(tool_name) != std::string::npos,
             std::string("tools/list missing tool ") + tool_name + ": " + list_resp);
    }

    // 4. tools/call -> tfe_import
    SendLine(
        in_pipe[1],
        R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"tfe_import","arguments":{"paths":["demo.py"]}}})");
    const std::string import_resp = ReadLine(reader);
    Expect(import_resp.find("\"isError\":false") != std::string::npos,
           "tfe_import failed: " + import_resp);
    Expect(import_resp.find("demo.py") != std::string::npos,
           "tfe_import output missing demo.py: " + import_resp);

    // 5. tools/call -> tfe_outline
    SendLine(
        in_pipe[1],
        R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"tfe_outline","arguments":{"target":"demo.py"}}})");
    const std::string outline_resp = ReadLine(reader);
    Expect(outline_resp.find("\"isError\":false") != std::string::npos,
           "tfe_outline failed: " + outline_resp);
    Expect(outline_resp.find("greet") != std::string::npos,
           "tfe_outline missing greet: " + outline_resp);

    // 6. tools/call -> tfe_context
    SendLine(
        in_pipe[1],
        R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"tfe_context","arguments":{"queries":["greet"]}}})");
    const std::string context_resp = ReadLine(reader);
    Expect(context_resp.find("\"isError\":false") != std::string::npos,
           "tfe_context failed: " + context_resp);
    const std::string marker = "greet [v:";
    const size_t v_pos = context_resp.find(marker);
    Expect(v_pos != std::string::npos,
           "tfe_context missing greet [v:...]: " + context_resp);
    const std::string ver_prefix = context_resp.substr(v_pos + marker.size(), 12);

    // 7. tools/call -> tfe_search
    SendLine(
        in_pipe[1],
        R"({"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"tfe_search","arguments":{"queries":["hello"]}}})");
    const std::string search_resp = ReadLine(reader);
    Expect(search_resp.find("\"isError\":false") != std::string::npos,
           "tfe_search failed: " + search_resp);
    Expect(search_resp.find("greet") != std::string::npos,
           "tfe_search missing greet: " + search_resp);

    // 8. tools/call -> tfe_show
    SendLine(
        in_pipe[1],
        R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"tfe_show","arguments":{"roles":["greet"]}}})");
    const std::string show_resp = ReadLine(reader);
    Expect(show_resp.find("\"isError\":false") != std::string::npos,
           "tfe_show failed: " + show_resp);
    Expect(show_resp.find("return \\\"hello\\\"") != std::string::npos,
           "tfe_show missing body: " + show_resp);

    // tools/call -> tfe_ls: no target lists managed files, a target lists children.
    SendLine(
        in_pipe[1],
        R"({"jsonrpc":"2.0","id":20,"method":"tools/call","params":{"name":"tfe_ls","arguments":{}}})");
    const std::string ls_files_resp = ReadLine(reader);
    Expect(ls_files_resp.find("\"isError\":false") != std::string::npos,
           "tfe_ls failed: " + ls_files_resp);
    Expect(ls_files_resp.find("demo.py") != std::string::npos,
           "tfe_ls with no target must list managed files: " + ls_files_resp);
    SendLine(
        in_pipe[1],
        R"({"jsonrpc":"2.0","id":21,"method":"tools/call","params":{"name":"tfe_ls","arguments":{"target":"demo.py"}}})");
    const std::string ls_resp = ReadLine(reader);
    Expect(ls_resp.find("greet") != std::string::npos,
           "tfe_ls on a file must list its children: " + ls_resp);

    // tools/call -> tfe_prepare_batch: a ready-to-send compact patch.
    SendLine(
        in_pipe[1],
        R"({"jsonrpc":"2.0","id":22,"method":"tools/call","params":{"name":"tfe_prepare_batch","arguments":{"queries":["greet"]}}})");
    const std::string batch_resp = ReadLine(reader);
    Expect(batch_resp.find("\"isError\":false") != std::string::npos,
           "tfe_prepare_batch failed: " + batch_resp);
    // The patch text is JSON-escaped inside the JSON-RPC envelope, so match the
    // field name and the role without assuming unescaped quotes.
    Expect(batch_resp.find("edits") != std::string::npos &&
               batch_resp.find("demo.greet") != std::string::npos,
           "tfe_prepare_batch must return an apply-ready edit batch: " + batch_resp);

    // tools/call -> tfe_add_role: before placement lands above the anchor sibling.
    const std::string new_role = "def prep():\n    return 0\n";
    const std::string add_req =
        R"({"jsonrpc":"2.0","id":23,"method":"tools/call","params":{"name":"tfe_add_role","arguments":{"parent":"demo.py","name":"prep","text":)" +
        rfl::json::write(new_role) + R"(,"before":"greet"}}})";
    SendLine(in_pipe[1], add_req);
    const std::string add_resp = ReadLine(reader);
    Expect(add_resp.find("\"isError\":false") != std::string::npos,
           "tfe_add_role with before failed: " + add_resp);
    Expect(add_resp.find("demo.prep") != std::string::npos,
           "tfe_add_role must surface the created role: " + add_resp);
    {
      const std::string rendered = ReadFile(root / "demo.py");
      const size_t prep_at = rendered.find("def prep");
      const size_t greet_at = rendered.find("def greet");
      Expect(prep_at != std::string::npos && greet_at != std::string::npos &&
                 prep_at < greet_at,
             "before placement did not land above the anchor: " + rendered);
    }

    // tools/call -> tfe_delete_role removes the role and its placeholder.
    SendLine(
        in_pipe[1],
        R"({"jsonrpc":"2.0","id":24,"method":"tools/call","params":{"name":"tfe_delete_role","arguments":{"role":"demo.prep"}}})");
    const std::string delete_resp = ReadLine(reader);
    Expect(delete_resp.find("\"isError\":false") != std::string::npos,
           "tfe_delete_role failed: " + delete_resp);
    Expect(ReadFile(root / "demo.py").find("def prep") == std::string::npos,
           "tfe_delete_role left the role in the rendered file");

    // 9. tools/call -> tfe_apply (valid compact patch)
    const std::string patch =
        "#@ greet [v:" + ver_prefix + "]\n<<<\n    return \"hello\"\n===\n    return \"world\"\n>>>\n";
    const std::string apply_req =
        R"({"jsonrpc":"2.0","id":8,"method":"tools/call","params":{"name":"tfe_apply","arguments":{"patch":)" +
        rfl::json::write(patch) + R"(}}})";
    SendLine(in_pipe[1], apply_req);
    const std::string apply_resp = ReadLine(reader);
    Expect(apply_resp.find("\"isError\":false") != std::string::npos,
           "tfe_apply failed: " + apply_resp);
    Expect(ReadFile(root / "demo.py").find("return \"world\"") != std::string::npos,
           "tfe_apply did not materialize demo.py on disk");

    // 10. tools/call -> tfe_apply with stale version returns isError:true without crashing
    const std::string bad_patch =
        "#@ greet [v:000000000000]\n<<<\n    return \"world\"\n===\n    return \"nope\"\n>>>\n";
    const std::string bad_apply_req =
        R"({"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":"tfe_apply","arguments":{"patch":)" +
        rfl::json::write(bad_patch) + R"(}}})";
    SendLine(in_pipe[1], bad_apply_req);
    const std::string bad_apply_resp = ReadLine(reader);
    Expect(bad_apply_resp.find("\"isError\":true") != std::string::npos,
           "stale tfe_apply should report isError:true: " + bad_apply_resp);

    // 11. tools/call -> tfe_sync after external edit updates the role tree
    WriteFile(root / "demo.py",
              "def greet(name: str) -> str:\n"
              "    return \"synced\"\n");
    SendLine(
        in_pipe[1],
        R"({"jsonrpc":"2.0","id":10,"method":"tools/call","params":{"name":"tfe_sync","arguments":{}}})");
    const std::string sync_resp = ReadLine(reader);
    Expect(sync_resp.find("\"isError\":false") != std::string::npos,
           "tfe_sync failed: " + sync_resp);

    SendLine(
        in_pipe[1],
        R"({"jsonrpc":"2.0","id":11,"method":"tools/call","params":{"name":"tfe_show","arguments":{"roles":["greet"]}}})");
    const std::string show_synced_resp = ReadLine(reader);
    Expect(show_synced_resp.find("return \\\"synced\\\"") != std::string::npos,
           "tfe_show after tfe_sync did not reflect external edit: " + show_synced_resp);

    // tools/call -> tfe_move_role renames in place and surfaces the new id.
    SendLine(
        in_pipe[1],
        R"({"jsonrpc":"2.0","id":25,"method":"tools/call","params":{"name":"tfe_move_role","arguments":{"role":"demo.greet","new_name":"salute"}}})");
    const std::string move_resp = ReadLine(reader);
    Expect(move_resp.find("\"isError\":false") != std::string::npos,
           "tfe_move_role failed: " + move_resp);
    Expect(move_resp.find("demo.salute") != std::string::npos,
           "tfe_move_role must surface the moved role: " + move_resp);

    // tools/call -> tfe_delete_role on the renamed role.
    SendLine(
        in_pipe[1],
        R"({"jsonrpc":"2.0","id":26,"method":"tools/call","params":{"name":"tfe_delete_role","arguments":{"role":"demo.salute"}}})");
    const std::string delete_moved_resp = ReadLine(reader);
    Expect(delete_moved_resp.find("\"isError\":false") != std::string::npos,
           "tfe_delete_role after a move failed: " + delete_moved_resp);

    // tools/call -> tfe_stats reports the telemetry counters.
    SendLine(
        in_pipe[1],
        R"({"jsonrpc":"2.0","id":27,"method":"tools/call","params":{"name":"tfe_stats","arguments":{"json":true}}})");
    const std::string stats_resp = ReadLine(reader);
    Expect(stats_resp.find("\"isError\":false") != std::string::npos,
           "tfe_stats failed: " + stats_resp);
    Expect(stats_resp.find("total_calls") != std::string::npos,
           "tfe_stats must report total_calls: " + stats_resp);

    cleanup();

    // A second session negotiates the current protocol revision (2025-11-25).
    tfe::code::Workspace workspace_v2(root);
    start_session(root, workspace_v2);
    SendLine(in_pipe[1],
             R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-11-25","capabilities":{},"clientInfo":{"name":"tfe-test","version":"1.0.0"}}})");
    const std::string init_v2 = ReadLine(reader);
    Expect(init_v2.find("\"2025-11-25\"") != std::string::npos,
           "initialize did not accept protocol 2025-11-25: " + init_v2);
    const std::string server_version =
        std::string("\"version\":\"") + TFE_CODE_VERSION + "\"";
    Expect(init_v2.find(server_version) != std::string::npos,
           "serverInfo.version must track the project version: " + init_v2);
    SendLine(in_pipe[1], R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
    SendLine(in_pipe[1], R"({"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}})");
    const std::string list_v2 = ReadLine(reader);
    Expect(list_v2.find("tfe_context") != std::string::npos,
           "tools/list under 2025-11-25 missing tfe_context: " + list_v2);
    cleanup();

    // An unknown future protocol revision must come back as either a spec
    // negotiation result (the server's supported version) or an explicit
    // rejection - never a hang and never an echo of the unknown version.
    tfe::code::Workspace workspace_v3(root);
    start_session(root, workspace_v3);
    SendLine(in_pipe[1],
             R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2099-01-01","capabilities":{},"clientInfo":{"name":"tfe-test","version":"1.0.0"}}})");
    const std::string init_v3 = ReadLine(reader);
    const bool negotiated = init_v3.find("\"2025-06-18\"") != std::string::npos ||
                            init_v3.find("\"2025-11-25\"") != std::string::npos;
    const bool rejected = init_v3.find("unsupported protocol version") != std::string::npos;
    Expect(negotiated || rejected, "unknown protocol version got neither a negotiated result "
                                   "nor an explicit rejection: " + init_v3);
    cleanup();
    Expect(server_exit_code == 0,
           "RunMcpServer returned non-zero exit code: " + std::to_string(server_exit_code));

    fs::remove_all(root);
    std::cout << "mcp_server_stdio_tests passed\n";
    return 0;
  } catch (const std::exception& error) {
    cleanup();
    std::cerr << error.what() << '\n';
    return 1;
  }
}
