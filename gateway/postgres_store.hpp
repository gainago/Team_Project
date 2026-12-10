#pragma once
#include "integration/export.hpp"

namespace trassa {
class PostgresStore {
  public:
    explicit PostgresStore(std::string dsn);
    void migrate(const std::string &filename) const;
    std::optional<SimConfig> latest_config() const;
    uint64_t save(const Dataset &dataset) const;
    ExportFile native_export(uint64_t run_id, uint32_t source) const;

  private:
    std::string dsn_;
};
} // namespace trassa
