#pragma once
#include "common/types.hpp"
namespace trassa {
struct ExportFile {
    std::string filename, mime, body;
};
ExportFile export_native(const Dataset &dataset, uint32_t source);
} // namespace trassa
