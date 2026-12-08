#include "lua.h"

#include <cstdint>
#include <cstring>

#include "../bytes.h"

const uint8_t Lua::header_magic[] = { 0x1B, 0x4C, 0x75, 0x61 };

namespace {

constexpr size_t kHeaderSize = 12;
// Lua itself limits function nesting to about 200 levels (LUAI_MAXCCALLS).
constexpr int kMaxNesting = 200;

// The only layout FunctionParser() understands: Lua 5.1, official format, little endian, 4-byte int, 4-byte size_t,
// 4-byte Instruction, 8-byte floating point lua_Number. Bytecode of any other Lua version or build uses a different
// layout, and parsing it as 5.1 would corrupt it.
const uint8_t kSupportedHeader[kHeaderSize] = { 0x1B, 0x4C, 0x75, 0x61, 0x51, 0x00, 0x01, 0x04, 0x04, 0x04, 0x08, 0x00 };

// Read-only walk over one function prototype with bounds checks. Mirrors the layout FunctionParser() assumes.
class Validator {
 public:
  Validator(const uint8_t* p, const uint8_t* end) : p_(p), end_(end) {}

  bool Function(int depth) {
    if (depth > kMaxNesting)
      return false;
    uint32_t n;
    // source name, linedefined, lastlinedefined, nups/numparams/is_vararg/maxstacksize
    if (!String() || !Skip(8) || !Skip(4))
      return false;
    // instructions
    if (!U32(&n) || !Skip(static_cast<uint64_t>(n) * 4))
      return false;
    // constants
    if (!U32(&n))
      return false;
    while (n--) {
      uint8_t type;
      if (!Byte(&type))
        return false;
      switch (type) {
        case 0:  // LUA_TNIL
          break;
        case 1:  // LUA_TBOOLEAN
          if (!Skip(1))
            return false;
          break;
        case 3:  // LUA_TNUMBER
          if (!Skip(8))
            return false;
          break;
        case 4:  // LUA_TSTRING
          if (!String())
            return false;
          break;
        default:
          return false;
      }
    }
    // nested prototypes
    if (!U32(&n))
      return false;
    while (n--) {
      if (!Function(depth + 1))
        return false;
    }
    // line info
    if (!U32(&n) || !Skip(static_cast<uint64_t>(n) * 4))
      return false;
    // local variables: name, startpc, endpc
    if (!U32(&n))
      return false;
    while (n--) {
      if (!String() || !Skip(8))
        return false;
    }
    // upvalue names
    if (!U32(&n))
      return false;
    while (n--) {
      if (!String())
        return false;
    }
    return true;
  }

  const uint8_t* position() const {
    return p_;
  }

 private:
  bool Skip(uint64_t n) {
    if (n > static_cast<uint64_t>(end_ - p_))
      return false;
    p_ += n;
    return true;
  }
  bool Byte(uint8_t* out) {
    if (p_ >= end_)
      return false;
    *out = *p_++;
    return true;
  }
  bool U32(uint32_t* out) {
    if (end_ - p_ < 4)
      return false;
    memcpy(out, p_, 4);
    p_ += 4;
    return true;
  }
  bool String() {
    uint32_t len;
    return U32(&len) && Skip(len);
  }

  const uint8_t* p_;
  const uint8_t* end_;
};

}  // namespace

// copied from an old code, need to refactor someday
void Lua::FunctionParser() {
  uint32_t i;
  uint8_t* oldp;

  // Function header
  i = ReadLE32(p_read_);
  p_read_ += i + 4;

  // remove Source name, Line defined and last line defined
  memset(p_write_, 0, 12);
  WriteLE32(p_write_ + 12, ReadLE32(p_read_ + 8));
  p_write_ += 0x10;
  p_read_ += 0xC;

  // Instruction list
  i = ReadLE32(p_read_) * 4 + 4;
  memmove(p_write_, p_read_, i);
  p_write_ += i;
  p_read_ += i;

  oldp = p_read_;
  // Constant list
  i = ReadLE32(p_read_);
  p_read_ += 4;
  while (i--) {
    switch (*p_read_++) {
      // 1=LUA_TBOOLEAN
      case 1:
        p_read_++;
        break;
      // 3=LUA_TNUMBER
      case 3:
        p_read_ += 8;
        break;
      // 4=LUA_TSTRING
      case 4:
        p_read_ += ReadLE32(p_read_) + 4;
    }
  }

  // Function prototype list
  i = ReadLE32(p_read_);
  p_read_ += 4;

  memmove(p_write_, oldp, p_read_ - oldp);
  p_write_ += p_read_ - oldp;
  while (i--) {
    FunctionParser();
  }

  // Source line position list (optional debug data)
  p_read_ += static_cast<size_t>(ReadLE32(p_read_)) * 4 + 4;

  // Local list (optional debug data)
  i = ReadLE32(p_read_);
  p_read_ += 4;
  while (i--) {
    p_read_ += ReadLE32(p_read_) + 12;
  }

  // Upvalue list (optional debug data)
  i = ReadLE32(p_read_);
  p_read_ += 4;
  while (i--) {
    p_read_ += ReadLE32(p_read_) + 4;
  }

  // strip above optional debug data
  memset(p_write_, 0, 12);
  p_write_ += 12;
}

size_t Lua::Leanify(size_t size_leanified /*= 0*/) {
  // The bytecode is rewritten in place, so it is checked completely before anything is written.
  if (size_ < kHeaderSize || memcmp(fp_, kSupportedHeader, kHeaderSize) != 0) {
    return Format::Leanify(size_leanified);
  }
  Validator validator(fp_ + kHeaderSize, fp_ + size_);
  if (!validator.Function(0)) {
    return Format::Leanify(size_leanified);
  }
  const uint8_t* parsed_end = validator.position();
  size_t trailing = fp_ + size_ - parsed_end;

  // header
  memmove(fp_ - size_leanified, fp_, kHeaderSize);
  p_read_ += kHeaderSize;
  p_write_ = p_read_ - size_leanified;
  fp_ -= size_leanified;
  FunctionParser();

  // keep anything that follows the main function untouched
  memmove(p_write_, parsed_end, trailing);
  p_write_ += trailing;

  return p_write_ - fp_;
}
