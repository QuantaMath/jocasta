#pragma once

#include <string>
#include <vector>

#include "common.h"

struct sqlite3;

namespace jocasta {

struct Migration {
    int version;
    const char* sql;
};

const std::vector<Migration>& migrations();
int latest_schema_version();

// Applies pending migrations on one writer connection, each in a transaction.
Status apply_migrations(sqlite3* db, int* out_version);

}  // namespace jocasta
