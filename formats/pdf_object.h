#ifndef FORMATS_PDF_OBJECT_H_
#define FORMATS_PDF_OBJECT_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// The PDF object model and its tokenizer/parser (ISO 32000-1 sections 7.2-7.3), shared by the reader, the writer and
// the verifier. Values keep exactly what a reader sees: numbers keep their original text (never reformatted through a
// double), strings and names keep their decoded bytes.
namespace pdf {

enum class Type { kNull, kBool, kNumber, kString, kName, kArray, kDict, kRef };

struct DictEntry;

struct Object {
  Type type = Type::kNull;
  bool boolean = false;
  // kNumber: the original lexeme. kString: the decoded bytes. kName: the decoded bytes, without the '/'.
  std::string text;
  // kRef
  uint32_t num = 0;
  uint16_t gen = 0;
  std::vector<Object> array;
  std::vector<DictEntry> dict;

  bool IsName(std::string_view name) const { return type == Type::kName && text == name; }
  bool IsInteger() const;
  // The value of a non-negative integer number, or false if this is not one (or it does not fit).
  bool GetUInt(uint64_t* value) const;

  // The value for |key| in a dictionary, or nullptr.
  const Object* Find(std::string_view key) const;
  Object* Find(std::string_view key);
  void Erase(std::string_view key);
  void Set(std::string_view key, Object value);

  static Object Name(std::string_view name);
  static Object Number(uint64_t value);
};

struct DictEntry {
  std::string key;
  Object value;
};

// Structural equality: what a reader sees. Dictionaries compare as unordered key sets.
bool Equal(const Object& a, const Object& b);

// Character classes (ISO 32000-1 section 7.2.2).
inline bool IsWhitespace(uint8_t c) {
  return c == 0 || c == '\t' || c == '\n' || c == '\f' || c == '\r' || c == ' ';
}
inline bool IsDelimiter(uint8_t c) {
  return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' ||
         c == '%';
}
inline bool IsRegular(uint8_t c) {
  return !IsWhitespace(c) && !IsDelimiter(c);
}

// Reads tokens and objects from a byte range. Every read is bounds-checked; any syntax it does not understand makes
// the call fail, and callers then pass the whole file through unchanged.
class Lexer {
 public:
  Lexer(const uint8_t* data, size_t size, size_t pos = 0) : data_(data), size_(size), pos_(pos) {}

  size_t pos() const { return pos_; }
  void set_pos(size_t pos) { pos_ = pos; }
  bool AtEnd() const { return pos_ >= size_; }

  void SkipWhitespace();
  // Whitespace and comments.
  void SkipWhitespaceAndComments();

  // Reads keyword |keyword| (after whitespace and comments), which must end at a delimiter, whitespace or the end.
  bool ReadKeyword(std::string_view keyword);
  // Whether the next token is |keyword|; does not move.
  bool PeekKeyword(std::string_view keyword);
  // Reads an unsigned decimal integer token.
  bool ReadUInt(uint64_t* value);

  // Reads one complete object (an "N G R" reference included). Comments inside it are skipped.
  bool ReadObject(Object* out);

 private:
  bool ReadObject(Object* out, int depth);
  bool ReadNumber(Object* out);
  bool ReadLiteralString(Object* out);
  bool ReadHexString(Object* out);
  bool ReadName(Object* out);
  // A run of regular characters.
  std::string_view ReadRegularToken();

  const uint8_t* data_;
  size_t size_;
  size_t pos_;
};

// Appends the shortest safe serialization of |obj| to |out|. A space is inserted before a token only where the
// previous byte and the token would otherwise run together.
void Serialize(const Object& obj, std::string* out);

}  // namespace pdf

#endif  // FORMATS_PDF_OBJECT_H_
