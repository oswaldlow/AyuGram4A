#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "tg3ds/mtproto/tl.hpp"
#include "tg3ds/mtproto/tl_schema_table.hpp"

namespace tg3ds::mtproto {

// Field kinds in the generated table (tools/gen_tl_walker.py emits the same
// numbering).
enum class TlKind : std::uint8_t {
    Int = 1,
    Long = 2,
    Double = 3,
    Int128 = 4,
    Int256 = 5,
    String = 6,
    Bool = 7,
    True = 8,
    Flags = 9,
    Vector = 10,
    Object = 11,
    BareVector = 12,
    Any = 13,
};

// Receives the primitive fields and object boundaries the walker passes
// while it skips an object. Field indexes match the generated table, so a
// consumer compares `field` against tl_schema::field::<ctor>_<name> and the
// parent pair against the constructor it descended from.
class TlVisitor {
public:
    virtual ~TlVisitor() = default;

    // Return false to abort the walk; the walker then reports failure.
    virtual bool begin_object(std::uint32_t constructor, std::size_t depth,
                              std::uint32_t parent_constructor,
                              std::uint16_t parent_field) {
        (void)constructor; (void)depth; (void)parent_constructor;
        (void)parent_field;
        return true;
    }
    virtual void end_object(std::uint32_t constructor, std::size_t depth) {
        (void)constructor; (void)depth;
    }
    // int, long, flags words, Bool (0/1) and flag-only `true` (always 1).
    virtual void on_integer(std::uint32_t constructor, std::uint16_t field,
                            std::int64_t value) {
        (void)constructor; (void)field; (void)value;
    }
    virtual void on_string(std::uint32_t constructor, std::uint16_t field,
                           const std::string& value) {
        (void)constructor; (void)field; (void)value;
    }
    virtual void on_double(std::uint32_t constructor, std::uint16_t field,
                           double value) {
        (void)constructor; (void)field; (void)value;
    }
};

const tl_schema::Constructor* find_constructor(std::uint32_t id);

// Walks one boxed object whose result type is `expected_type`
// (tl_schema::kAnyType accepts any type). Returns false with `error` set on
// an unknown constructor, a type mismatch, or truncated data; the reader is
// desynchronized afterwards and the caller must discard the response.
bool walk_object(TlReader& reader, std::uint16_t expected_type,
                 TlVisitor* visitor, std::string& error);

// Walks a boxed Vector<T> of objects of `elem_type`.
bool walk_object_vector(TlReader& reader, std::uint16_t elem_type,
                        TlVisitor* visitor, std::string& error);

}  // namespace tg3ds::mtproto
