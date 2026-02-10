#include "app/config.h"

#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace mwt::app {

static void print_usage(const char *prog) {
  std::cerr << "Usage: " << prog
            << " [--bind 0.0.0.0] [--port 8080] [--db data/mwt.db] [--data-dir data] "
               "[--max-upload-mb 600] [--no-cors]\n"
            << "\n"
            << "Operator tools (run once and exit):\n"
            << "  --list-users\n"
            << "  --reset-password <username> <new_password>\n"
            << "  --set-admin <username> <0|1>\n";
}

Config parse_args(int argc, char **argv) {
  Config cfg;

  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];

    auto require_value = [&](const char *name) -> std::string {
      if (i + 1 >= argc) throw std::runtime_error(std::string("Missing value for ") + name);
      return argv[++i];
    };

    if (arg == "--bind") {
      cfg.bind_host = require_value("--bind");
    } else if (arg == "--port") {
      cfg.port = std::stoi(require_value("--port"));
    } else if (arg == "--db") {
      cfg.db_path = require_value("--db");
    } else if (arg == "--data-dir") {
      cfg.data_dir = require_value("--data-dir");
    } else if (arg == "--max-upload-mb") {
      cfg.max_upload_mb = std::stoi(require_value("--max-upload-mb"));
    } else if (arg == "--no-cors") {
      cfg.enable_cors = false;
    } else if (arg == "--list-users") {
      cfg.list_users = true;
    } else if (arg == "--reset-password") {
      cfg.reset_password = true;
      cfg.reset_password_username = require_value("--reset-password <username>");
      cfg.reset_password_new_password = require_value("--reset-password <new_password>");
    } else if (arg == "--set-admin") {
      cfg.set_admin = true;
      cfg.set_admin_username = require_value("--set-admin <username>");
      const std::string v = require_value("--set-admin <0|1>");
      if (v == "1" || v == "true" || v == "yes" || v == "on") {
        cfg.set_admin_value = true;
      } else if (v == "0" || v == "false" || v == "no" || v == "off") {
        cfg.set_admin_value = false;
      } else {
        throw std::runtime_error("Invalid --set-admin value (expected 0/1/true/false): " + v);
      }
    } else if (arg == "--help" || arg == "-h") {
      print_usage(argv[0]);
      std::exit(0);
    } else {
      print_usage(argv[0]);
      throw std::runtime_error("Unknown argument: " + arg);
    }
  }

  const int tool_modes = (cfg.list_users ? 1 : 0) + (cfg.reset_password ? 1 : 0) + (cfg.set_admin ? 1 : 0);
  if (tool_modes > 1) {
    throw std::runtime_error("Only one of --list-users / --reset-password / --set-admin can be used at a time");
  }

  if (cfg.port <= 0 || cfg.port > 65535) throw std::runtime_error("Invalid --port");
  if (cfg.max_upload_mb <= 0 || cfg.max_upload_mb > 2048) throw std::runtime_error("Invalid --max-upload-mb");
  if (cfg.db_path.empty()) throw std::runtime_error("Invalid --db");
  if (cfg.data_dir.empty()) throw std::runtime_error("Invalid --data-dir");
  if (cfg.bind_host.empty()) throw std::runtime_error("Invalid --bind");

  return cfg;
}

}  // namespace mwt::app
