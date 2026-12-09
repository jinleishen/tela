#include "check.h"
#include "core/check.h"
#include "core/os.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace {

using check::require;

void check_oom_table_with_other_processes() {
  h3::GpuVramSnapshot snap;
  snap.device = 0;
  snap.name = "RTX 3090";
  snap.used_mib = 23873;
  snap.free_mib = 703;
  snap.total_mib = 24576;
  snap.processes = {
      {3524001, 20696, "seppia serve"},
      {3524786, 3092, "fast-embeddinggemma serve"},
      {1542, 9, "Xorg"},
  };
  const std::string msg = h3::format_oom(snap, "preflight", 999999);
  require(msg.find("GPU 0 (RTX 3090) out of memory: 0.7 / 24.0 GiB free (23.3 GiB used) [preflight]") != std::string::npos,
          "header mismatch: " + msg);
  require(msg.find("PID") != std::string::npos && msg.find("VRAM") != std::string::npos && msg.find("PROCESS") != std::string::npos,
          "table columns missing: " + msg);
  require(msg.find("3524001") != std::string::npos && msg.find("20,696 MiB") != std::string::npos &&
              msg.find("seppia serve") != std::string::npos,
          "top process row missing: " + msg);
  require(msg.find("3524786") != std::string::npos && msg.find("3,092 MiB") != std::string::npos,
          "second process row missing: " + msg);
  require(msg.find("3524001") < msg.find("3524786"), "process order mismatch");
  require(msg.find("kill 3524001") != std::string::npos || msg.find("taskkill /PID 3524001 /F") != std::string::npos,
          "actionable kill hint missing: " + msg);
}

void check_oom_table_self_only() {
  h3::GpuVramSnapshot snap;
  snap.device = 1;
  snap.name = "RTX PRO 6000";
  snap.used_mib = 94000;
  snap.free_mib = 2000;
  snap.total_mib = 96000;
  snap.processes = {{4242, 94000, "tela render"}};
  const std::string msg = h3::format_oom(snap, "cudaMalloc", 4242);
  require(msg.find("tela render (this process)") != std::string::npos, "self tag missing: " + msg);
  require(msg.find("lower --vram-budget") != std::string::npos, "self-OOM budget hint missing: " + msg);
}

void check_oom_no_smi_fallback() {
  h3::GpuVramSnapshot snap;
  snap.device = 0;
  const std::string msg = h3::format_oom(snap, "cudaSetDevice", 100);
  require(msg == "GPU 0 out of memory [cudaSetDevice]", "fallback mismatch: " + msg);
}

void check_preflight_oom_wddm_unaccounted() {
  h3::GpuVramSnapshot wddm_busy;
  wddm_busy.total_mib = 16303;
  wddm_busy.used_mib = 12800;
  wddm_busy.free_mib = 3503;
  wddm_busy.processes = {{9001, 0, "python.exe"}};
  require(h3::is_preflight_oom(wddm_busy, 4096, 4242),
          "WDDM N/A per-process VRAM must still fail fast when external usage leaves < 4 GiB free");

  h3::GpuVramSnapshot empty_4gb;
  empty_4gb.total_mib = 4096;
  empty_4gb.used_mib = 200;
  empty_4gb.free_mib = 3896;
  require(!h3::is_preflight_oom(empty_4gb, 4096, 4242),
          "idle 4 GiB GPU must not false-positive preflight OOM");

  h3::GpuVramSnapshot self_held;
  self_held.total_mib = 8192;
  self_held.used_mib = 5200;
  self_held.free_mib = 2992;
  self_held.processes = {{4242, 5000, "tela"}};
  require(!h3::is_preflight_oom(self_held, 4096, 4242),
          "VRAM held by this process must not trigger external-process preflight OOM");

  h3::GpuVramSnapshot exact_min;
  exact_min.total_mib = 16384;
  exact_min.used_mib = 12288;
  exact_min.free_mib = 4096;
  exact_min.processes = {{9001, 0, "dwm.exe"}};
  require(!h3::is_preflight_oom(exact_min, 4096, 4242),
          "free_mib == min_free_mib must not false-positive preflight OOM");

  h3::GpuVramSnapshot unknown_total;
  unknown_total.total_mib = 0;
  unknown_total.free_mib = 0;
  require(!h3::is_preflight_oom(unknown_total, 4096, 4242),
          "total_mib == 0 must not false-positive preflight OOM");
}

void check_nvidia_smi_csv_parser_fixtures() {
#ifndef _WIN32
  check::ScratchDir scratch("oom_smi_csv");
  const std::filesystem::path fake_smi = scratch.dir / "nvidia-smi";
  {
    std::ofstream out(fake_smi);
    out << "#!/bin/sh\n"
        << "case \"$*\" in\n"
        << "  *--query-gpu=*)\n"
        << "    printf 'malformed,line\\n'\n"
        << "    printf '99, 00000000:FF:00.0, GPU-fake-uuid, NVIDIA GeForce RTX 4070, 11800, 480, 12288\\n'\n"
        << "    ;;\n"
        << "  *--query-compute-apps=*)\n"
        << "    printf 'bad_row\\n'\n"
        << "    printf 'GPU-fake-uuid, 7777, /usr/bin/python.exe, [N/A]\\n'\n"
        << "    printf 'GPU-fake-uuid, 8888, /usr/bin/blender, 0\\n'\n"
        << "    printf 'GPU-fake-uuid, 9999, /usr/bin/worker, 10240\\n'\n"
        << "    ;;\n"
        << "esac\n";
  }
  ::chmod(fake_smi.c_str(), 0755);
  const std::string prev_path = h3::os::env_var("PATH");
  check::EnvGuard path_guard("PATH", scratch.dir.string() + ":" + prev_path);
  check::EnvGuard vis_guard("CUDA_VISIBLE_DEVICES", "");

  const std::string msg = h3::format_oom(h3::detail::query_vram(99, {}, fake_smi.string()), "wddm_csv");
  require(msg.find("RTX 4070") != std::string::npos, "CSV parser extracted GPU name: " + msg);
  require(msg.find("10,240 MiB") != std::string::npos && msg.find("worker") != std::string::npos,
          "CSV parser extracted numeric process MiB: " + msg);
  require(msg.find("7777") != std::string::npos && msg.find("python.exe") != std::string::npos,
          "CSV parser tolerated WDDM [N/A] VRAM row: " + msg);
#endif
}

int mock_smi(int argc, char** argv) {
  const std::string_view mode(argv[1]);
  if (mode.starts_with("--query-gpu=")) {
    std::puts("0, 00000000:FF:00.0, GPU-other, NVIDIA Other, 1, 999, 1000");
    std::puts("7, 00000000:01:00.0, GPU-test, NVIDIA Test, 3000, 3000, 6000");
    return 0;
  }
  if (mode.starts_with("--query-compute-apps=")) {
    if (argc < 4 || std::string_view(argv[2]) != "-i" || std::string_view(argv[3]) != "7") return 23;
    std::puts("GPU-other, 999, wrong-device, 4096");
    std::puts("GPU-test, 100, sentinel-compute, 4294967295");
    std::puts("GPU-test, 101, unavailable-compute, [N/A]");
    std::puts("GPU-test, 102, overflow-compute, 18446744073709551615");
    std::puts("GPU-test, 104, valid-compute, 256");
    return 0;
  }
  if (mode == "pmon") {
    if (argc != 8 || std::string_view(argv[2]) != "-i" || std::string_view(argv[3]) != "7") return 24;
    if (h3::os::env_var("TELA_TEST_SMI_FAIL") == "hang") {
      std::atomic<int> blocked{0};
      blocked.wait(0);
    }
    std::puts("# gpu pid type fb ccpm command");
    std::puts("0 999 C 4096 0 wrong-device");
    std::puts("7 100 C 4294967295 4294967295 sentinel-pmon");
    std::puts("7 101 C - - unavailable-pmon");
    std::puts("7 102 C 18446744073709551615 0 overflow-pmon");
    std::puts("7 103 C 1024 0 valid-pmon");
    return h3::os::env_var("TELA_TEST_SMI_FAIL").empty() ? 0 : 25;
  }
  return 26;
}

void check_monitoring(const std::filesystem::path& self) {
  check::ScratchDir scratch("oom_smi_process");
  const auto smi = scratch.dir / (h3::os::k_is_windows ? "nvidia-smi.exe" : "nvidia-smi");
  std::filesystem::copy_file(self, smi);
  check::EnvGuard vis_guard("CUDA_VISIBLE_DEVICES", "0");
  check::EnvGuard fail_guard("TELA_TEST_SMI_FAIL", "");
  const auto snap = h3::detail::query_vram(0, "0000:01:00.0", smi.string());
  require(snap.total_mib == 6000 && snap.free_mib == 3000, "PCI match preserves device memory");
  require(snap.processes.size() == 5, "only matched GPU processes retained");
  require(snap.processes.front().pid == 103 && snap.processes.front().used_mib == 1024,
          "pmon must use matched nonzero physical index");
  for (const auto& proc : snap.processes) {
    if (proc.pid == 104) require(proc.used_mib == 256, "valid compute-apps memory retained");
    else require(proc.pid == 103 || proc.used_mib == 0, "unavailable process memory must not enter OOM accounting");
  }
  require(h3::is_preflight_oom(snap, 4096), "device-level memory safety remains enabled");
  h3::os::set_env("TELA_TEST_SMI_FAIL", "1");
  const auto failed = h3::detail::query_vram(0, "0000:01:00.0", smi.string());
  require(failed.processes.size() == 4, "nonzero pmon exit must discard partial output");
  require(h3::is_preflight_oom(failed, 4096), "failed process query preserves device-level safety");
  h3::os::set_env("TELA_TEST_SMI_FAIL", "hang");
  const auto start = std::chrono::steady_clock::now();
  const auto stalled = h3::detail::query_vram(0, "0000:01:00.0", smi.string());
  require(std::chrono::steady_clock::now() - start < std::chrono::seconds(8), "pmon deadline bounds preflight");
  require(stalled.processes.size() == 4 && h3::is_preflight_oom(stalled, 4096),
          "stalled pmon preserves device-level safety");
}

void check_process_deadlines(const std::filesystem::path& self) {
  for (const std::string mode : {"--block", "--closed-output"}) {
    const auto start = std::chrono::steady_clock::now();
    std::string error;
    {
      h3::os::Process proc({self.string(), mode}, true, true);
      error = check::error_of([&] {
        (void)proc.read_all(200);
        (void)proc.finish(200);
      });
    }
    require(error.find("timed out") != std::string::npos, "blocked child must report timeout: " + error);
    require(std::chrono::steady_clock::now() - start < std::chrono::seconds(5),
            "timeout must also bound destruction and reap the child");
  }
  h3::os::Process output({self.string(), "--large-output"}, false, true);
  require(output.read_all(5000).size() == 131072, "drain output exceeding pipe capacity");
  require(output.finish(5000) == 0, "successful child exit");
}

}

int main(int argc, char** argv) {
  if (argc > 1) {
    const std::string_view mode(argv[1]);
    if (mode == "--block" || mode == "--closed-output") {
      if (mode == "--closed-output") std::fclose(stdout);
      std::atomic<int> blocked{0};
      blocked.wait(0);
      return 1;
    }
    if (mode == "--large-output") {
      const std::string bytes(131072, 'x');
      return std::fwrite(bytes.data(), 1, bytes.size(), stdout) == bytes.size() ? 0 : 1;
    }
    return mock_smi(argc, argv);
  }
  return check::run("core_oom_report", [&] {
    check_oom_table_with_other_processes();
    check_oom_table_self_only();
    check_oom_no_smi_fallback();
    check_preflight_oom_wddm_unaccounted();
    check_nvidia_smi_csv_parser_fixtures();
    check_monitoring(std::filesystem::absolute(argv[0]));
    check_process_deadlines(std::filesystem::absolute(argv[0]));
  });
}
