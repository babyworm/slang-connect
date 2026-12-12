#pragma once

#include "slang/ast/Expression.h"
#include "slang/ast/TimingControl.h"

#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace sv_cdccheck {

// The declared indices of a constant bit or part select, including +: and -:.
std::optional<slang::ConstantRange> selectedIndices(const slang::ast::Expression& select,
                                                    const slang::ast::Expression& value);

bool levelSensitive(const slang::ast::TimingControl& timing);

// Two memory ports may write the same array from separate clocked blocks.
// Discover these collisions only in scopes with dynamic write targets.
class DynamicWriters {
public:
    explicit DynamicWriters(const slang::ast::Scope& scope) : scope_(scope) {}
    std::string suffix(const slang::ast::Expression& target);

private:
    void scan();
    const slang::ast::Scope& scope_;
    bool scanned_ = false;
    std::unordered_map<const slang::ast::Expression*, std::string> suffixes_;
};

// Only a block writing every bit can own the aggregate FF name. Otherwise
// each fixed slice needs its own name so a read of another slice cannot
// resolve to this block before the bit-aware connectivity walk runs.
class SliceWriters {
public:
    template <class Assignment>
    explicit SliceWriters(const slang::ast::Scope& scope, const std::vector<Assignment>& writes) {
        using EK = slang::ast::ExpressionKind;
        for (const auto& write : writes) {
            if (write.target && (write.target->kind == EK::ElementSelect || write.target->kind == EK::RangeSelect))
                ranges_.try_emplace(write.lhs_name);
        }
        if (ranges_.empty())
            return;
        for (const auto& write : writes)
            if (write.target && ranges_.contains(write.lhs_name))
                record(scope, write.lhs_name, *write.target);
        finish();
    }

    std::string fixedSuffix(const std::string& name, const slang::ast::Expression& target) const;
    std::string suffix(const std::string& name, const slang::ast::Expression& target, DynamicWriters& dynamic) const {
        return dynamic.suffix(target) + fixedSuffix(name, target);
    }

private:
    void record(const slang::ast::Scope& scope, const std::string& name, const slang::ast::Expression& target);
    void finish();
    struct Coverage {
        slang::ConstantRange full;
        std::vector<slang::ConstantRange> parts;
        bool nested = false;
    };
    std::unordered_map<std::string, Coverage> ranges_;
};

} // namespace sv_cdccheck
