#include "pdf_object.h"

#include <string>

namespace pdf {

namespace {

// Deeper nesting than this is treated as malformed (it also bounds the recursion).
constexpr int kMaxDepth = 256;

int HexValue(uint8_t c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

bool IsDigit(uint8_t c) {
  return c >= '0' && c <= '9';
}

bool AllDigits(std::string_view s) {
  if (s.empty())
    return false;
  for (char c : s)
    if (!IsDigit(static_cast<uint8_t>(c)))
      return false;
  return true;
}

// Whether |s| is a PDF number: [+-]? (digits [. digits?] | . digits).
bool IsNumberLexeme(std::string_view s) {
  size_t i = 0;
  if (i < s.size() && (s[i] == '+' || s[i] == '-'))
    i++;
  bool digits = false, dot = false;
  for (; i < s.size(); i++) {
    if (IsDigit(static_cast<uint8_t>(s[i]))) {
      digits = true;
    } else if (s[i] == '.' && !dot) {
      dot = true;
    } else {
      return false;
    }
  }
  return digits;
}

}  // namespace

bool Object::IsInteger() const {
  if (type != Type::kNumber)
    return false;
  std::string_view s = text;
  if (!s.empty() && (s[0] == '+' || s[0] == '-'))
    s.remove_prefix(1);
  return AllDigits(s);
}

bool Object::GetUInt(uint64_t* value) const {
  if (type != Type::kNumber)
    return false;
  std::string_view s = text;
  if (!s.empty() && s[0] == '+')
    s.remove_prefix(1);
  if (!AllDigits(s) || s.size() > 18)
    return false;
  uint64_t v = 0;
  for (char c : s)
    v = v * 10 + static_cast<uint64_t>(c - '0');
  *value = v;
  return true;
}

const Object* Object::Find(std::string_view key) const {
  if (type != Type::kDict)
    return nullptr;
  for (const auto& entry : dict)
    if (entry.key == key)
      return &entry.value;
  return nullptr;
}

Object* Object::Find(std::string_view key) {
  return const_cast<Object*>(static_cast<const Object*>(this)->Find(key));
}

void Object::Erase(std::string_view key) {
  for (auto it = dict.begin(); it != dict.end(); ++it) {
    if (it->key == key) {
      dict.erase(it);
      return;
    }
  }
}

void Object::Set(std::string_view key, Object value) {
  if (Object* existing = Find(key)) {
    *existing = std::move(value);
    return;
  }
  dict.push_back(DictEntry{ std::string(key), std::move(value) });
}

Object Object::Name(std::string_view name) {
  Object o;
  o.type = Type::kName;
  o.text = name;
  return o;
}

Object Object::Number(uint64_t value) {
  Object o;
  o.type = Type::kNumber;
  o.text = std::to_string(value);
  return o;
}

bool Equal(const Object& a, const Object& b) {
  if (a.type != b.type)
    return false;
  switch (a.type) {
    case Type::kNull:
      return true;
    case Type::kBool:
      return a.boolean == b.boolean;
    case Type::kNumber:
    case Type::kString:
    case Type::kName:
      return a.text == b.text;
    case Type::kRef:
      return a.num == b.num && a.gen == b.gen;
    case Type::kArray:
      if (a.array.size() != b.array.size())
        return false;
      for (size_t i = 0; i < a.array.size(); i++)
        if (!Equal(a.array[i], b.array[i]))
          return false;
      return true;
    case Type::kDict:
      // Keys are unique (the parser rejects duplicates), so equal sizes + every key found means equal sets.
      if (a.dict.size() != b.dict.size())
        return false;
      for (const auto& entry : a.dict) {
        const Object* other = b.Find(entry.key);
        if (!other || !Equal(entry.value, *other))
          return false;
      }
      return true;
  }
  return false;
}

void Lexer::SkipWhitespace() {
  while (pos_ < size_ && IsWhitespace(data_[pos_]))
    pos_++;
}

void Lexer::SkipWhitespaceAndComments() {
  while (pos_ < size_) {
    if (IsWhitespace(data_[pos_])) {
      pos_++;
    } else if (data_[pos_] == '%') {
      while (pos_ < size_ && data_[pos_] != '\r' && data_[pos_] != '\n')
        pos_++;
    } else {
      break;
    }
  }
}

std::string_view Lexer::ReadRegularToken() {
  size_t start = pos_;
  while (pos_ < size_ && IsRegular(data_[pos_]))
    pos_++;
  return std::string_view(reinterpret_cast<const char*>(data_) + start, pos_ - start);
}

bool Lexer::ReadKeyword(std::string_view keyword) {
  SkipWhitespaceAndComments();
  size_t start = pos_;
  if (ReadRegularToken() == keyword)
    return true;
  pos_ = start;
  return false;
}

bool Lexer::PeekKeyword(std::string_view keyword) {
  size_t start = pos_;
  bool found = ReadKeyword(keyword);
  pos_ = start;
  return found;
}

bool Lexer::ReadUInt(uint64_t* value) {
  SkipWhitespaceAndComments();
  size_t start = pos_;
  std::string_view token = ReadRegularToken();
  if (!AllDigits(token) || token.size() > 18) {
    pos_ = start;
    return false;
  }
  uint64_t v = 0;
  for (char c : token)
    v = v * 10 + static_cast<uint64_t>(c - '0');
  *value = v;
  return true;
}

bool Lexer::ReadObject(Object* out) {
  return ReadObject(out, 0);
}

bool Lexer::ReadNumber(Object* out) {
  std::string_view token = ReadRegularToken();
  if (!IsNumberLexeme(token))
    return false;
  out->type = Type::kNumber;
  out->text = token;
  // "N G R": a reference. Only unsigned integers qualify.
  if (!AllDigits(token))
    return true;
  size_t after_first = pos_;
  SkipWhitespaceAndComments();
  std::string_view gen = ReadRegularToken();
  if (AllDigits(gen)) {
    SkipWhitespaceAndComments();
    if (ReadRegularToken() == "R") {
      uint64_t num_value = 0, gen_value = 0;
      if (!out->GetUInt(&num_value) || token.size() > 10 || gen.size() > 5)
        return false;
      for (char c : gen)
        gen_value = gen_value * 10 + static_cast<uint64_t>(c - '0');
      if (num_value > UINT32_MAX || gen_value > UINT16_MAX)
        return false;
      out->type = Type::kRef;
      out->text.clear();
      out->num = static_cast<uint32_t>(num_value);
      out->gen = static_cast<uint16_t>(gen_value);
      return true;
    }
  }
  pos_ = after_first;
  return true;
}

bool Lexer::ReadLiteralString(Object* out) {
  // At '('.
  pos_++;
  std::string s;
  int depth = 1;
  while (pos_ < size_) {
    uint8_t c = data_[pos_++];
    if (c == '\\') {
      if (pos_ >= size_)
        return false;
      uint8_t e = data_[pos_++];
      switch (e) {
        case 'n': s += '\n'; break;
        case 'r': s += '\r'; break;
        case 't': s += '\t'; break;
        case 'b': s += '\b'; break;
        case 'f': s += '\f'; break;
        case '(': s += '('; break;
        case ')': s += ')'; break;
        case '\\': s += '\\'; break;
        case '\r':
          // Line continuation: backslash + EOL is dropped.
          if (pos_ < size_ && data_[pos_] == '\n')
            pos_++;
          break;
        case '\n':
          break;
        default:
          if (e >= '0' && e <= '7') {
            int value = e - '0';
            for (int i = 0; i < 2 && pos_ < size_ && data_[pos_] >= '0' && data_[pos_] <= '7'; i++)
              value = value * 8 + (data_[pos_++] - '0');
            s += static_cast<char>(value & 0xFF);
          } else {
            // An unknown escape: the backslash is ignored.
            s += static_cast<char>(e);
          }
      }
    } else if (c == '(') {
      depth++;
      s += '(';
    } else if (c == ')') {
      if (--depth == 0) {
        out->type = Type::kString;
        out->text = std::move(s);
        return true;
      }
      s += ')';
    } else if (c == '\r') {
      // An unescaped EOL (CR, LF or CR LF) reads as one LF.
      if (pos_ < size_ && data_[pos_] == '\n')
        pos_++;
      s += '\n';
    } else {
      s += static_cast<char>(c);
    }
  }
  return false;
}

bool Lexer::ReadHexString(Object* out) {
  // At '<' (not "<<").
  pos_++;
  std::string s;
  int high = -1;
  while (pos_ < size_) {
    uint8_t c = data_[pos_++];
    if (c == '>') {
      if (high >= 0)
        s += static_cast<char>(high << 4);
      out->type = Type::kString;
      out->text = std::move(s);
      return true;
    }
    if (IsWhitespace(c))
      continue;
    int v = HexValue(c);
    if (v < 0)
      return false;
    if (high < 0) {
      high = v;
    } else {
      s += static_cast<char>((high << 4) | v);
      high = -1;
    }
  }
  return false;
}

bool Lexer::ReadName(Object* out) {
  // At '/'.
  pos_++;
  std::string_view token = ReadRegularToken();
  std::string name;
  for (size_t i = 0; i < token.size(); i++) {
    if (token[i] == '#') {
      if (token.size() - i < 3)
        return false;
      int hi = HexValue(static_cast<uint8_t>(token[i + 1]));
      int lo = HexValue(static_cast<uint8_t>(token[i + 2]));
      if (hi < 0 || lo < 0)
        return false;
      name += static_cast<char>((hi << 4) | lo);
      i += 2;
    } else {
      name += token[i];
    }
  }
  out->type = Type::kName;
  out->text = std::move(name);
  return true;
}

bool Lexer::ReadObject(Object* out, int depth) {
  if (depth > kMaxDepth)
    return false;
  *out = Object();
  SkipWhitespaceAndComments();
  if (pos_ >= size_)
    return false;
  uint8_t c = data_[pos_];
  switch (c) {
    case '(':
      return ReadLiteralString(out);
    case '/':
      return ReadName(out);
    case '[': {
      pos_++;
      out->type = Type::kArray;
      while (true) {
        SkipWhitespaceAndComments();
        if (pos_ >= size_)
          return false;
        if (data_[pos_] == ']') {
          pos_++;
          return true;
        }
        Object item;
        if (!ReadObject(&item, depth + 1))
          return false;
        out->array.push_back(std::move(item));
      }
    }
    case '<': {
      if (pos_ + 1 >= size_ || data_[pos_ + 1] != '<')
        return ReadHexString(out);
      pos_ += 2;
      out->type = Type::kDict;
      while (true) {
        SkipWhitespaceAndComments();
        if (pos_ + 1 < size_ && data_[pos_] == '>' && data_[pos_ + 1] == '>') {
          pos_ += 2;
          return true;
        }
        if (pos_ >= size_ || data_[pos_] != '/')
          return false;
        Object key;
        if (!ReadName(&key))
          return false;
        // Duplicate keys: readers disagree on which one wins.
        if (out->Find(key.text))
          return false;
        Object value;
        if (!ReadObject(&value, depth + 1))
          return false;
        out->dict.push_back(DictEntry{ std::move(key.text), std::move(value) });
      }
    }
    default:
      break;
  }
  if (!IsRegular(c))
    return false;
  if (IsDigit(c) || c == '+' || c == '-' || c == '.')
    return ReadNumber(out);
  std::string_view keyword = ReadRegularToken();
  if (keyword == "true" || keyword == "false") {
    out->type = Type::kBool;
    out->boolean = keyword == "true";
    return true;
  }
  if (keyword == "null")
    return true;
  return false;
}

namespace {

// A regular token must not touch the one before it. A trailing '/' is the empty name (a '/' inside a name is
// escaped), which a regular character would extend just the same.
void BeginToken(uint8_t first, std::string* out) {
  if (IsRegular(first) && !out->empty() &&
      (IsRegular(static_cast<uint8_t>(out->back())) || out->back() == '/'))
    *out += ' ';
}

void SerializeName(const std::string& name, std::string* out) {
  static const char kHex[] = "0123456789ABCDEF";
  *out += '/';
  for (char ch : name) {
    uint8_t c = static_cast<uint8_t>(ch);
    if (c < 0x21 || c > 0x7E || c == '#' || IsDelimiter(c)) {
      *out += '#';
      *out += kHex[c >> 4];
      *out += kHex[c & 15];
    } else {
      *out += ch;
    }
  }
}

void SerializeString(const std::string& s, std::string* out) {
  // Parentheses need no escape when they are balanced.
  int depth = 0;
  bool balanced = true;
  size_t escapes = 0;
  for (char c : s) {
    if (c == '(') {
      depth++;
    } else if (c == ')') {
      if (--depth < 0)
        balanced = false;
    } else if (c == '\\' || c == '\r') {
      escapes++;
    }
  }
  if (depth != 0)
    balanced = false;
  if (!balanced) {
    for (char c : s)
      if (c == '(' || c == ')')
        escapes++;
  }
  if (s.size() + escapes > 2 * s.size()) {
    static const char kHex[] = "0123456789ABCDEF";
    *out += '<';
    for (char ch : s) {
      uint8_t c = static_cast<uint8_t>(ch);
      *out += kHex[c >> 4];
      *out += kHex[c & 15];
    }
    *out += '>';
    return;
  }
  *out += '(';
  for (char c : s) {
    if (c == '\\' || (!balanced && (c == '(' || c == ')'))) {
      *out += '\\';
      *out += c;
    } else if (c == '\r') {
      *out += "\\r";
    } else {
      *out += c;
    }
  }
  *out += ')';
}

}  // namespace

void Serialize(const Object& obj, std::string* out) {
  switch (obj.type) {
    case Type::kNull:
      BeginToken('n', out);
      *out += "null";
      return;
    case Type::kBool:
      BeginToken('t', out);
      *out += obj.boolean ? "true" : "false";
      return;
    case Type::kNumber:
      BeginToken(static_cast<uint8_t>(obj.text[0]), out);
      *out += obj.text;
      return;
    case Type::kRef:
      BeginToken('0', out);
      *out += std::to_string(obj.num);
      *out += ' ';
      *out += std::to_string(obj.gen);
      *out += " R";
      return;
    case Type::kName:
      SerializeName(obj.text, out);
      return;
    case Type::kString:
      SerializeString(obj.text, out);
      return;
    case Type::kArray:
      *out += '[';
      for (const auto& item : obj.array)
        Serialize(item, out);
      *out += ']';
      return;
    case Type::kDict:
      *out += "<<";
      for (const auto& entry : obj.dict) {
        SerializeName(entry.key, out);
        Serialize(entry.value, out);
      }
      *out += ">>";
      return;
  }
}

}  // namespace pdf
