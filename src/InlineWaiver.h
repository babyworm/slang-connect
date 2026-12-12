#pragma once

#include "GlobUtil.h"

#include <slang/text/SourceLocation.h>
#include <slang/text/SourceManager.h>

#include <fstream>
#include <initializer_list>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace svlens {

// Matches a directive on a declaration line or immediately above it.
// A path is mandatory for findings that can occur in multiple instances.
class InlineWaiver {
public:
    // Where a directive was found and what it said, for waiver provenance.
    struct Match {
        std::string file;
        size_t line = 0;
        std::string rule;
        std::string scope; // the `path=` value, empty when absent
        std::string reason;
    };

    bool matches(const slang::SourceManager* manager, slang::SourceLocation location,
                 std::initializer_list<std::string_view> ruleIds, const std::string& fullPath, bool requirePath) {
        return find(manager, location, ruleIds, fullPath, requirePath).has_value();
    }

    std::optional<Match> find(const slang::SourceManager* manager, slang::SourceLocation location,
                              std::initializer_list<std::string_view> ruleIds, const std::string& fullPath,
                              bool requirePath) {
        if (!manager || !location.valid())
            return std::nullopt;
        const std::string filename(manager->getFileName(location));
        if (filename.empty())
            return std::nullopt;

        auto [it, inserted] = linesByFile_.try_emplace(filename);
        if (inserted) {
            std::ifstream file(filename);
            std::string line;
            while (std::getline(file, line))
                it->second.push_back(std::move(line));
        }

        auto matchesLine = [&](size_t lineNumber) -> std::optional<Match> {
            if (lineNumber == 0 || lineNumber > it->second.size())
                return std::nullopt;
            const auto& text = it->second[lineNumber - 1];
            constexpr std::string_view marker = "// svlens: waive ";
            const auto pos = text.find(marker);
            if (pos == std::string::npos)
                return std::nullopt;
            const auto body = text.substr(pos + marker.size());
            const auto reason = body.find(" reason: ");
            const auto reasonStart = reason == std::string::npos ? reason : body.find_first_not_of(" \t", reason + 9);
            if (reasonStart == std::string::npos)
                return std::nullopt;

            std::istringstream fields(body.substr(0, reason));
            std::string rule;
            std::string scope;
            std::string extra;
            if (!(fields >> rule) || (fields >> scope && fields >> extra))
                return std::nullopt;
            bool ruleMatches = false;
            for (const auto candidate : ruleIds)
                ruleMatches |= candidate == rule;
            if (!ruleMatches)
                return std::nullopt;
            Match match{filename, lineNumber, rule, {}, body.substr(reasonStart)};
            if (scope.empty())
                return requirePath ? std::nullopt : std::optional<Match>(match);
            if (!scope.starts_with("path="))
                return std::nullopt;
            match.scope = scope.substr(5);
            const bool pathMatches = requirePath ? match.scope == fullPath : connect::globMatch(match.scope, fullPath);
            return pathMatches ? std::optional<Match>(match) : std::nullopt;
        };

        const auto line = static_cast<size_t>(manager->getLineNumber(location));
        if (auto match = matchesLine(line))
            return match;
        return line > 1 ? matchesLine(line - 1) : std::nullopt;
    }

private:
    std::unordered_map<std::string, std::vector<std::string>> linesByFile_;
};

} // namespace svlens
