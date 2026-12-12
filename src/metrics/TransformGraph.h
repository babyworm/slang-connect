#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace metrics {

// Identifies a signal or part of a signal in the design
struct ValueRef {
    std::string hier_path;   // e.g. "top.sub.sig"
    std::string base_name;   // e.g. "sig"
    std::string selector;    // e.g. "[7:0]", "[3]", "" if full
    enum Kind { Net, Port, FfQ, FfDSink, Const, Unknown } kind = Net;
    bool approximate = false;
    // Const only: the folded value ("8'h11"), so that two different
    // constants are different values (a branch choosing between them is a
    // mux). Not part of canonical(): every constant is the "__const" source.
    std::string literal;
    // Index into TransformGraph::unsupported_events that explains why an
    // approximate reference is approximate (e.g. an unpacked struct
    // member); -1 otherwise. A cone that reads the reference reaches it.
    int32_t unsupported_event = -1;

    // Packed selections in LSB-relative coordinates survive aliasing and
    // changes of declared index range. Zero width means unknown or whole.
    uint32_t bit_offset = 0;
    uint32_t bit_width = 0;

    bool dynamicSelect() const { return selector.find('?') != std::string::npos; }

    std::string canonical() const {
        if (selector.empty()) return hier_path;
        return hier_path + selector;
    }

    bool operator==(const ValueRef& o) const {
        return hier_path == o.hier_path && selector == o.selector && literal == o.literal;
    }
};

struct ValueRefHash {
    size_t operator()(const ValueRef& v) const {
        auto h1 = std::hash<std::string>{}(v.hier_path);
        auto h2 = std::hash<std::string>{}(v.selector);
        return h1 ^ (h2 << 1);
    }
};

// Represents a single transformation operation
struct TransformNode {
    uint32_t id = 0;

    enum OpKind {
        Alias,      // direct passthrough / assignment
        Slice,      // bit/range select
        Concat,     // concatenation
        Replicate,  // replication
        Cast,       // type conversion
        Unary,      // unary operator (not, negate, etc.)
        Binary,     // binary operator (add, xor, etc.)
        Mux,        // conditional/ternary
        Compare,    // comparison operators
        UnknownOp   // unsupported construct
    };
    OpKind op_kind = UnknownOp;
    std::string op_detail;    // e.g. "add", "xor", "eq"

    std::vector<ValueRef> inputs;
    ValueRef output;

    std::string source_loc;   // debug only, excluded from signature
    bool approximate = false;
    uint32_t bit_width = 0;

    // Index into TransformGraph::unsupported_events when this node only
    // exists because a construct could not be decomposed (an unsupported
    // statement or expression, or a for loop that was not unrolled);
    // -1 otherwise. Cones that contain such a node are approximate and the
    // event lists their roots.
    int32_t unsupported_event = -1;

    // Canonical signature for normalization (excludes source_loc)
    std::string signature() const {
        std::string sig = opKindStr();
        if (!op_detail.empty())
            sig += ":" + op_detail;
        sig += ":" + std::to_string(bit_width);
        sig += ":" + std::to_string(inputs.size());
        return sig;
    }

    // Stride-normalizable key: strips specific range values from Slice ops
    std::string strideKey() const {
        if (op_kind == Slice) {
            return std::string("slice:") + std::to_string(bit_width) +
                   ":" + std::to_string(inputs.size());
        }
        return signature();
    }

    std::string opKindStr() const {
        switch (op_kind) {
            case Alias:     return "alias";
            case Slice:     return "slice";
            case Concat:    return "concat";
            case Replicate: return "replicate";
            case Cast:      return "cast";
            case Unary:     return "unary";
            case Binary:    return "binary";
            case Mux:       return "mux";
            case Compare:   return "compare";
            case UnknownOp: return "unknown";
        }
        return "unknown";
    }
};

// Records an unsupported or approximate construct encountered
struct UnsupportedEvent {
    std::string kind;       // e.g. "procedural_block", "for_loop_too_large"
    std::string source_loc; // "file:line" of the construct
    // Human-readable description. Once the roots are known,
    // finishUnsupportedDetail appends the location and the affected roots
    // ("... at f.sv:12; affects roots: output:y").
    std::string detail;
    // Roots whose cone reaches this construct, as "<root_kind>:<root_id>".
    std::vector<std::string> roots;
};

// Describes a detected flip-flop (one per register variable)
struct FFInfo {
    std::string name;       // hierarchical register name, e.g. "u0.q"
    ValueRef q_ref;         // Q output reference
    ValueRef d_ref;         // where the next-state (D-side) value lives
};

// The provenance-preserving transformation graph
struct TransformGraph {
    std::vector<TransformNode> nodes;

    // Maps a signal canonical name -> indices into nodes[] that drive it.
    // std::map for deterministic iteration and O(log N) prefix lookup.
    std::map<std::string, std::vector<uint32_t>> drivers_by_value;
    // A fixed-address driver does not exclude writes through a runtime index.
    std::unordered_map<std::string, std::vector<uint32_t>> indexed_writes;

    // Root signals (output ports, FF D-side sinks). A root's base_name is
    // its report root_id: the port name for outputs, the hierarchical
    // register name for ff_d roots. hier_path/selector say where the
    // cone starts.
    std::vector<ValueRef> roots;

    // Detected flip-flops
    std::vector<FFInfo> flip_flops;

    // Unsupported constructs encountered during extraction
    std::vector<UnsupportedEvent> unsupported_events;

    uint32_t addNode(TransformNode node) {
        node.id = static_cast<uint32_t>(nodes.size());
        auto key = node.output.canonical();
        drivers_by_value[key].push_back(node.id);
        if (node.output.dynamicSelect())
            indexed_writes[node.output.hier_path].push_back(node.id);
        nodes.push_back(std::move(node));
        return nodes.back().id;
    }

    // Nodes that can drive `ref`, sorted by id:
    //  - a whole signal ("y") is driven by its own drivers and by those of
    //    every part select ("y[7:0]", "y[15:8]");
    //  - a fixed part ("y[7:0]") sees whole, exact and indexed writes.
    //    Without an exact match, or for a dynamic read, consider every
    //    part driver except those known to be disjoint. A read of a gap
    //    in a partially driven net is not a new primary input.
    std::vector<uint32_t> driversOf(const ValueRef& ref, bool* hasWrites = nullptr) const {
        std::vector<uint32_t> out;
        if (hasWrites)
            *hasWrites = false;
        auto add = [&](const std::vector<uint32_t>& ids) {
            if (hasWrites)
                *hasWrites = true;
            for (uint32_t id : ids) {
                const auto& target = nodes[id].output;
                if (ref.bit_width && target.bit_width &&
                    (ref.bit_offset >= target.bit_offset + target.bit_width ||
                     target.bit_offset >= ref.bit_offset + ref.bit_width))
                    continue;
                out.push_back(id);
            }
        };
        auto addParts = [&] {
            const std::string prefix = ref.hier_path + "[";
            for (auto it = drivers_by_value.lower_bound(prefix);
                 it != drivers_by_value.end() && it->first.compare(0, prefix.size(), prefix) == 0; ++it)
                add(it->second);
        };
        const auto exact = drivers_by_value.find(ref.canonical());
        if (exact != drivers_by_value.end())
            add(exact->second);
        if (ref.selector.empty()) {
            addParts();
        } else {
            if (auto it = drivers_by_value.find(ref.hier_path); it != drivers_by_value.end())
                add(it->second);
            if (exact == drivers_by_value.end() || ref.dynamicSelect())
                addParts();
            else if (auto it = indexed_writes.find(ref.hier_path); it != indexed_writes.end())
                add(it->second);
        }
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }
};

} // namespace metrics
