#pragma once

#include <string>

namespace mwt::app {

struct Config {
  std::string bind_host = "127.0.0.1";
  int port = 8080;
  std::string db_path = "data/mwt.db";
  std::string data_dir = "data";
  bool enable_cors = true;
  int max_upload_mb = 600;

  // Operator tools (run once and exit)
  bool list_users = false;
  bool reset_password = false;
  std::string reset_password_username;
  std::string reset_password_new_password;
  bool set_admin = false;
  std::string set_admin_username;
  bool set_admin_value = false;
};

Config parse_args(int argc, char **argv);

}  // namespace mwt::app
