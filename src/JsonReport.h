#pragma once
#include "ReportGenerator.h"
#include <string>
#include <unordered_map>
namespace connect {
// connect_report.json "version"; docs/schema/connect_report.md lists what each one changed.
inline constexpr const char* kConnectReportVersion = "1.1";

class JsonReportGenerator : public IReportGenerator {
public:
    void generate(const ReportData& data, std::ostream& out) const override;
};

// `connections[*].status` per "source|dest" key: the first active issue
// type on that connection (connections without one are "OK").
std::unordered_map<std::string, std::string> connectionStatusMap(const std::vector<Issue>& active);

// The current run in the shape --diff reads from a baseline report, so
// both sides of a diff are keyed exactly as connect_report.json records them.
DiffInput diffInputFromReport(const ReportData& data);
} // namespace connect
