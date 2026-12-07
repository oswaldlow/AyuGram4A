#include "tg3ds/mtproto/tl_walker.hpp"

#include <algorithm>
#include <cstdio>

namespace tg3ds::mtproto {
namespace {

constexpr std::uint32_t kVectorConstructor = 0x1cb5c415U;
constexpr std::uint32_t kBoolTrue = 0x997275b5U;
constexpr std::uint32_t kBoolFalse = 0xbc799737U;
// Real objects nest a handful of levels (message > media > document >
// attribute). A bound keeps a hostile payload from exhausting the 3DS stack.
constexpr std::size_t kMaxDepth = 40;
constexpr std::size_t kMaxFlagWords = 4;

struct Walk {
    TlReader& reader;
    TlVisitor* visitor;
    std::string& error;
};

bool fail(Walk& walk, const char* what) {
    if (walk.error.empty()) {
        walk.error = what;
    }
    return false;
}

bool walk_boxed(Walk& walk, std::uint16_t expected_type, std::size_t depth,
                std::uint32_t parent_constructor, std::uint16_t parent_field);

bool walk_primitive(Walk& walk, TlKind kind, std::uint32_t constructor,
                    std::uint16_t field) {
    switch (kind) {
        case TlKind::Int: {
            std::int32_t value = 0;
            if (!walk.reader.get_i32(value)) return fail(walk, "truncated int");
            if (walk.visitor) walk.visitor->on_integer(constructor, field, value);
            return true;
        }
        case TlKind::Long: {
            std::int64_t value = 0;
            if (!walk.reader.get_i64(value)) return fail(walk, "truncated long");
            if (walk.visitor) walk.visitor->on_integer(constructor, field, value);
            return true;
        }
        case TlKind::Double: {
            double value = 0;
            if (!walk.reader.get_f64(value)) return fail(walk, "truncated double");
            if (walk.visitor) walk.visitor->on_double(constructor, field, value);
            return true;
        }
        case TlKind::Int128:
            return walk.reader.skip(16) || fail(walk, "truncated int128");
        case TlKind::Int256:
            return walk.reader.skip(32) || fail(walk, "truncated int256");
        case TlKind::String: {
            std::string value;
            if (!walk.reader.get_string(value)) return fail(walk, "truncated string");
            if (walk.visitor) walk.visitor->on_string(constructor, field, value);
            return true;
        }
        case TlKind::Bool: {
            std::uint32_t value = 0;
            if (!walk.reader.get_u32(value)) return fail(walk, "truncated Bool");
            if (value != kBoolTrue && value != kBoolFalse) {
                return fail(walk, "invalid Bool constructor");
            }
            if (walk.visitor) {
                walk.visitor->on_integer(constructor, field,
                                         value == kBoolTrue ? 1 : 0);
            }
            return true;
        }
        default:
            return fail(walk, "unexpected field kind");
    }
}

bool walk_vector(Walk& walk, const tl_schema::Field& field,
                 std::uint32_t constructor, std::uint16_t field_index,
                 std::size_t depth) {
    if (static_cast<TlKind>(field.kind) == TlKind::Vector) {
        std::uint32_t vector_constructor = 0;
        if (!walk.reader.get_u32(vector_constructor) ||
            vector_constructor != kVectorConstructor) {
            return fail(walk, "expected a vector");
        }
    }
    std::int32_t count = 0;
    if (!walk.reader.get_i32(count) || count < 0 ||
        static_cast<std::size_t>(count) > walk.reader.remaining()) {
        return fail(walk, "vector count exceeds the payload");
    }
    const TlKind elem_kind = static_cast<TlKind>(field.elem_kind);
    for (std::int32_t index = 0; index < count; ++index) {
        if (elem_kind == TlKind::Object) {
            if (!walk_boxed(walk, field.elem_type, depth + 1, constructor,
                            field_index)) {
                return false;
            }
        } else if (!walk_primitive(walk, elem_kind, constructor, field_index)) {
            return false;
        }
    }
    return true;
}

bool walk_fields(Walk& walk, const tl_schema::Constructor& ctor,
                 std::size_t depth) {
    std::uint32_t flags[kMaxFlagWords] = {};
    std::size_t flag_words = 0;
    for (std::uint16_t index = 0; index < ctor.field_count; ++index) {
        const tl_schema::Field& field =
            tl_schema::kFields[ctor.first_field + index];
        if (field.cond != 0) {
            if (field.cond > flag_words) {
                return fail(walk, "field depends on an undeclared flags word");
            }
            if ((flags[field.cond - 1] & (1U << field.bit)) == 0) {
                continue;
            }
        }
        switch (static_cast<TlKind>(field.kind)) {
            case TlKind::Flags: {
                std::uint32_t value = 0;
                if (!walk.reader.get_u32(value)) return fail(walk, "truncated flags");
                if (flag_words >= kMaxFlagWords) return fail(walk, "too many flags words");
                flags[flag_words++] = value;
                if (walk.visitor) walk.visitor->on_integer(ctor.id, index, value);
                break;
            }
            case TlKind::True:
                if (walk.visitor) walk.visitor->on_integer(ctor.id, index, 1);
                break;
            case TlKind::Vector:
            case TlKind::BareVector:
                if (!walk_vector(walk, field, ctor.id, index, depth)) return false;
                break;
            case TlKind::Object:
                if (!walk_boxed(walk, field.type, depth + 1, ctor.id, index)) {
                    return false;
                }
                break;
            case TlKind::Any:
                if (!walk_boxed(walk, tl_schema::kAnyType, depth + 1, ctor.id,
                                index)) {
                    return false;
                }
                break;
            default:
                if (!walk_primitive(walk, static_cast<TlKind>(field.kind),
                                    ctor.id, index)) {
                    return false;
                }
                break;
        }
    }
    return true;
}

bool walk_boxed(Walk& walk, std::uint16_t expected_type, std::size_t depth,
                std::uint32_t parent_constructor, std::uint16_t parent_field) {
    if (depth > kMaxDepth) {
        return fail(walk, "object nesting too deep");
    }
    std::uint32_t id = 0;
    if (!walk.reader.get_u32(id)) {
        return fail(walk, "truncated constructor");
    }
    const tl_schema::Constructor* ctor = find_constructor(id);
    if (ctor == nullptr) {
        if (walk.error.empty()) {
            char buffer[48];
            std::snprintf(buffer, sizeof(buffer), "unknown constructor 0x%08x",
                          static_cast<unsigned>(id));
            walk.error = buffer;
        }
        return false;
    }
    if (expected_type != tl_schema::kAnyType && ctor->type != expected_type) {
        return fail(walk, "constructor does not match the expected type");
    }
    if (walk.visitor &&
        !walk.visitor->begin_object(id, depth, parent_constructor,
                                    parent_field)) {
        return fail(walk, "visitor aborted the walk");
    }
    if (!walk_fields(walk, *ctor, depth)) {
        return false;
    }
    if (walk.visitor) {
        walk.visitor->end_object(id, depth);
    }
    return true;
}

}  // namespace

const tl_schema::Constructor* find_constructor(std::uint32_t id) {
    const tl_schema::Constructor* begin = tl_schema::kConstructors;
    const tl_schema::Constructor* end = begin + tl_schema::kConstructorCount;
    const tl_schema::Constructor* found = std::lower_bound(
        begin, end, id,
        [](const tl_schema::Constructor& entry, std::uint32_t value) {
            return entry.id < value;
        });
    return found != end && found->id == id ? found : nullptr;
}

bool walk_object(TlReader& reader, std::uint16_t expected_type,
                 TlVisitor* visitor, std::string& error) {
    error.clear();
    Walk walk{reader, visitor, error};
    return walk_boxed(walk, expected_type, 0, 0, 0);
}

bool walk_object_vector(TlReader& reader, std::uint16_t elem_type,
                        TlVisitor* visitor, std::string& error) {
    error.clear();
    Walk walk{reader, visitor, error};
    std::uint32_t vector_constructor = 0;
    std::int32_t count = 0;
    if (!reader.get_u32(vector_constructor) ||
        vector_constructor != kVectorConstructor || !reader.get_i32(count) ||
        count < 0 || static_cast<std::size_t>(count) > reader.remaining()) {
        return fail(walk, "expected a vector of objects");
    }
    for (std::int32_t index = 0; index < count; ++index) {
        if (!walk_boxed(walk, elem_type, 1, 0, 0)) {
            return false;
        }
    }
    return true;
}

}  // namespace tg3ds::mtproto
