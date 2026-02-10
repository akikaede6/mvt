#pragma once

namespace mwt::db {

class Database;

void apply_migrations(Database &db);

}  // namespace mwt::db

