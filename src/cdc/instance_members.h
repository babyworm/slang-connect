#pragma once

#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/util/SmallVector.h"

#include <ranges>

namespace sv_cdccheck {

// Instance arrays add indices to the instance path, not a parent module.
// Clock, FF and connectivity walks must see the same elaborated instances.
inline auto instanceMembers(const slang::ast::Scope& scope) {
    using namespace slang::ast;
    slang::SmallVector<const Symbol*, 32> members;
    auto append = [&](auto&& self, const Symbol& symbol) -> void {
        if (symbol.kind != SymbolKind::InstanceArray) {
            members.push_back(&symbol);
            return;
        }
        for (const auto* element : symbol.as<InstanceArraySymbol>().elements)
            if (element)
                self(self, *element);
    };
    for (const auto& member : scope.members())
        append(append, member);
    return std::move(members) | std::views::transform([](const Symbol* member) -> const Symbol& { return *member; });
}

inline std::string instanceName(const slang::ast::InstanceSymbol& inst) {
    if (inst.arrayPath.empty())
        return std::string(inst.name);
    auto path = inst.getHierarchicalPath();
    return path.substr(path.rfind('.') + 1);
}

} // namespace sv_cdccheck
