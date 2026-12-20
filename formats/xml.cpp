#include "xml.h"

#include <cctype>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "../log.h"
#include "../leanify.h"
#include "../utils.h"
#include "base64.h"
#include "data_uri.h"
#include "../options.h"

using std::map;
using std::string;
using std::vector;

namespace {

bool IsNameStartChar(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == ':' || static_cast<uint8_t>(c) >= 0x80;
}

bool IsNameChar(char c) {
  return IsNameStartChar(c) || (c >= '0' && c <= '9') || c == '-' || c == '.';
}

// pugixml expands the predefined entities and character references; any "&name;" left in a parsed value is an
// entity it could not resolve (or a literal that was written as "&amp;name;", which is harmless to skip too).
bool ContainsEntityReference(const char* s) {
  for (const char* amp = strchr(s, '&'); amp; amp = strchr(amp + 1, '&')) {
    const char* p = amp + 1;
    if (!IsNameStartChar(*p))
      continue;
    while (IsNameChar(*p))
      p++;
    if (*p == ';')
      return true;
  }
  return false;
}

bool HasUnresolvedEntities(pugi::xml_node node) {
  if (ContainsEntityReference(node.value()))
    return true;
  for (pugi::xml_attribute attr : node.attributes()) {
    if (ContainsEntityReference(attr.value()))
      return true;
  }
  for (pugi::xml_node child : node.children()) {
    if (HasUnresolvedEntities(child))
      return true;
  }
  return false;
}

bool IsUtf16(pugi::xml_encoding encoding) {
  return encoding == pugi::encoding_utf16_le || encoding == pugi::encoding_utf16_be;
}

// The encoding named in the XML declaration, in lower case; empty if there is none.
string DeclaredEncoding(const pugi::xml_document& doc) {
  string encoding;
  for (pugi::xml_node child : doc.children()) {
    if (child.type() == pugi::node_declaration) {
      encoding = child.attribute("encoding").value();
      break;
    }
  }
  for (char& c : encoding)
    c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
  return encoding;
}

}  // namespace

Xml::Xml(void* p, size_t s, int depth) : Format(p, s, depth) {
  // parse_pi keeps processing instructions such as <?xml-stylesheet?> and <?mso-application?>; parse_ws_pcdata keeps
  // whitespace-only text so that RemoveInsignificantWhitespace() can decide what is safe to drop. Comments are not
  // parsed and therefore removed.
  // pugixml reads UTF-16 and UTF-32 input as arrays of uint16_t / uint32_t, so it needs aligned data; a file inside a
  // container can start at any address. (load_buffer copies the data anyway: the result doesn't depend on this.)
  const void* data = fp_;
  std::vector<uint32_t> aligned;
  if (reinterpret_cast<uintptr_t>(fp_) % alignof(uint32_t) != 0) {
    aligned.resize(size_ / sizeof(uint32_t) + 1);
    memcpy(aligned.data(), fp_, size_);
    data = aligned.data();
  }
  pugi::xml_parse_result result =
      doc_.load_buffer(data, size_,
                       pugi::parse_default | pugi::parse_declaration | pugi::parse_doctype | pugi::parse_pi |
                           pugi::parse_ws_pcdata);
  is_valid_ = result;
  encoding_ = result.encoding;
  if (is_valid_)
    has_unresolved_entities_ = HasUnresolvedEntities(doc_);
}

namespace {
// https://github.com/svg/svgo/blob/master/plugins/_collections.js
const map<string, string> kCommonDefaultAttributes = { { "x", "0" },
                                                       { "y", "0" },
                                                       { "clip", "auto" },
                                                       { "clip-path", "none" },
                                                       { "clip-rule", "nonzero" },
                                                       { "mask", "none" },
                                                       { "opacity", "1" },
                                                       { "solid-color", "#000" },
                                                       { "solid-opacity", "1" },
                                                       { "stop-color", "#000" },
                                                       { "stop-opacity", "1" },
                                                       { "fill-opacity", "1" },
                                                       { "fill-rule", "nonzero" },
                                                       { "fill", "#000" },
                                                       { "stroke", "none" },
                                                       { "stroke-width", "1" },
                                                       { "stroke-linecap", "butt" },
                                                       { "stroke-linejoin", "miter" },
                                                       { "stroke-miterlimit", "4" },
                                                       { "stroke-dasharray", "none" },
                                                       { "stroke-dashoffset", "0" },
                                                       { "stroke-opacity", "1" },
                                                       { "paint-order", "normal" },
                                                       { "vector-effect", "none" },
                                                       { "viewport-fill", "none" },
                                                       { "viewport-fill-opacity", "1" },
                                                       { "display", "inline" },
                                                       { "visibility", "visible" },
                                                       { "marker-start", "none" },
                                                       { "marker-mid", "none" },
                                                       { "marker-end", "none" },
                                                       { "color-interpolation", "sRGB" },
                                                       { "color-interpolation-filters", "linearRGB" },
                                                       { "color-rendering", "auto" },
                                                       { "shape-rendering", "auto" },
                                                       { "text-rendering", "auto" },
                                                       { "image-rendering", "auto" },
                                                       { "buffered-rendering", "auto" },
                                                       { "font-style", "normal" },
                                                       { "font-variant", "normal" },
                                                       { "font-weight", "normal" },
                                                       { "font-stretch", "normal" },
                                                       { "font-size", "medium" },
                                                       { "font-size-adjust", "none" },
                                                       { "kerning", "auto" },
                                                       { "letter-spacing", "normal" },
                                                       { "word-spacing", "normal" },
                                                       { "text-decoration", "none" },
                                                       { "text-anchor", "start" },
                                                       { "text-overflow", "clip" },
                                                       { "writing-mode", "lr-tb" },
                                                       { "glyph-orientation-vertical", "auto" },
                                                       { "glyph-orientation-horizontal", "0deg" },
                                                       { "direction", "ltr" },
                                                       { "unicode-bidi", "normal" },
                                                       { "dominant-baseline", "auto" },
                                                       { "alignment-baseline", "baseline" },
                                                       { "baseline-shift", "baseline" },
                                                       { "slope", "1" },
                                                       { "intercept", "0" },
                                                       { "amplitude", "1" },
                                                       { "exponent", "1" },
                                                       { "offset", "0" },
                                                       { "preserveAspectRatio", "xMidYMid" } };

const map<string, map<string, string>> kSingleDefaultAttributes = {
  { "a", { { "target", "_self" } } },
  { "svg",
    { { "width", "100%" },
      { "height", "100%" },
      { "zoomAndPan", "magnify" },
      { "baseProfile", "none" },
      { "contentScriptType", "application/ecmascript" },
      { "contentStyleType", "text/css" } } },
  { "filter",
    { { "primitiveUnits", "userSpaceOnUse" },
      { "x", "-10%" },
      { "y", "-10%" },
      { "width", "120%" },
      { "height", "120%" } } },
  { "mask",
    { { "maskUnits", "objectBoundingBox" },
      { "maskContentUnits", "userSpaceOnUse" },
      { "x", "-10%" },
      { "y", "-10%" },
      { "width", "120%" },
      { "height", "120%" } } }
};

void TraverseElements(pugi::xml_node node, std::function<void(pugi::xml_node)> callback) {
  // cannot use ranged loop here because we need to store the next_sibling before recursion so that if child was removed
  // the loop won't be terminated
  for (pugi::xml_node child = node.first_child(), next; child; child = next) {
    next = child.next_sibling();
    TraverseElements(child, callback);
  }

  callback(node);
}

bool IsWhitespaceOnly(const char* s) {
  for (; *s; s++) {
    if (*s != ' ' && *s != '\t' && *s != '\n' && *s != '\r')
      return false;
  }
  return true;
}

bool IsTextNode(pugi::xml_node node) {
  return node.type() == pugi::node_pcdata || node.type() == pugi::node_cdata;
}

// Remove whitespace-only text nodes where they cannot matter: outside xml:space="preserve" and only in elements that
// contain no other text. In mixed content (<text>a <tspan>b</tspan> <tspan>c</tspan></text>, XHTML paragraphs) the
// whitespace between elements is rendered and must stay.
void RemoveInsignificantWhitespace(pugi::xml_node node, bool preserve) {
  if (node.type() == pugi::node_element) {
    const char* space = node.attribute("xml:space").value();
    if (strcmp(space, "preserve") == 0)
      preserve = true;
    else if (strcmp(space, "default") == 0)
      preserve = false;

    // Workaround for some PowerPoint that don't have xml:space="preserve"
    if (strcmp(node.name(), "p:sld") == 0 &&
        strcmp(node.attribute("xmlns:p").value(), "http://schemas.openxmlformats.org/presentationml/2006/main") == 0)
      preserve = true;

    // SVG text content elements hold mixed content even when a given instance has no other text.
    const char* name = node.name();
    if (strcmp(name, "text") == 0 || strcmp(name, "tspan") == 0 || strcmp(name, "textPath") == 0)
      preserve = true;
  }

  bool mixed = false;
  for (pugi::xml_node child : node.children()) {
    if (IsTextNode(child) && !IsWhitespaceOnly(child.value())) {
      mixed = true;
      break;
    }
  }

  for (pugi::xml_node child = node.first_child(), next; child; child = next) {
    next = child.next_sibling();
    if (child.type() == pugi::node_pcdata) {
      if (!preserve && !mixed && IsWhitespaceOnly(child.value()))
        node.remove_child(child);
    } else if (child.type() == pugi::node_element) {
      RemoveInsignificantWhitespace(child, preserve);
    }
  }
}

string Trim(const string& s) {
  const size_t begin = s.find_first_not_of(" \t\r\n");
  if (begin == string::npos)
    return "";
  return s.substr(begin, s.find_last_not_of(" \t\r\n") - begin + 1);
}

// The value of |property| in a style attribute ("fill:red; stroke:none"), or nullopt if it does not set it.
std::optional<string> StyleProperty(const char* style, const char* property) {
  std::optional<string> result;
  const string declarations = style;
  size_t pos = 0;
  while (pos < declarations.size()) {
    size_t end = declarations.find(';', pos);
    if (end == string::npos)
      end = declarations.size();
    const string declaration = declarations.substr(pos, end - pos);
    const size_t colon = declaration.find(':');
    if (colon != string::npos && Trim(declaration.substr(0, colon)) == property)
      result = ShrinkSpace(Trim(declaration.substr(colon + 1)).c_str());  // the last declaration wins
    pos = end + 1;
  }
  return result;
}

// Check the parent and ancestor of the given node if the attribute is an override
bool IsOverride(pugi::xml_node node, const char* name, const string& value) {
  for (pugi::xml_node n = node.parent(); n; n = n.parent()) {
    // A style property beats the presentation attribute of the same element.
    std::optional<string> inherited = StyleProperty(n.attribute("style").value(), name);
    if (!inherited) {
      pugi::xml_attribute n_attr = n.attribute(name);
      if (!n_attr.empty())
        inherited = n_attr.value();
    }
    // Stop at the first parent that sets the property, we can safely remove the attribute in the current node if
    // this parent has the same value, even if there's another parent higher up in the tree which has a different value
    // for this attribute (in which case we won't be able to remove the default attribute in this parent).
    if (inherited) {
      if (*inherited != value)
        return true;
      break;
    }
  }
  return false;
}

// On these elements an absent x or y means "continue from the current text position", not 0.
bool IsPositionedTextElement(const char* name) {
  return strcmp(name, "tspan") == 0 || strcmp(name, "tref") == 0 || strcmp(name, "altGlyph") == 0;
}

// Style sheets (<style>, <?xml-stylesheet?>) can set properties on any element, so an ancestor's computed value is
// unknown and no explicit default can be assumed redundant.
bool HasStyleSheet(const pugi::xml_document& doc) {
  return doc.find_node([](pugi::xml_node n) {
    return (n.type() == pugi::node_element && strcmp(n.name(), "style") == 0) ||
           (n.type() == pugi::node_pi && strcmp(n.name(), "xml-stylesheet") == 0);
  });
}

// Check if the given attribute is the default
bool IsDefaultAttribute(const map<string, string>* single_default_attrs, const string& name, const string& value) {
  if (single_default_attrs) {
    auto it = single_default_attrs->find(name);
    if (it != single_default_attrs->end())
      return it->second == value;
  }
  // Fallback to common
  auto it = kCommonDefaultAttributes.find(name);
  return it != kCommonDefaultAttributes.end() && it->second == value;
}

// Ids referenced by <use>, <tref>, ... ("#id" in href / xlink:href) anywhere in the document.
void CollectReferencedIds(pugi::xml_node node, std::set<string>* ids) {
  for (pugi::xml_attribute attr : node.attributes()) {
    if ((strcmp(attr.name(), "href") == 0 || strcmp(attr.name(), "xlink:href") == 0) && attr.value()[0] == '#')
      ids->insert(attr.value() + 1);
  }
  for (pugi::xml_node child : node.children())
    CollectReferencedIds(child, ids);
}

// Ids referenced as url(#id) (fill, mask, clip-path, marker-*, filter, ...) in any attribute, including style.
void CollectUrlReferencedIds(pugi::xml_node node, std::set<string>* ids) {
  for (pugi::xml_attribute attr : node.attributes()) {
    const string value = attr.value();
    for (size_t pos = value.find("url("); pos != string::npos; pos = value.find("url(", pos + 4)) {
      size_t p = value.find_first_not_of(" \t\r\n'\"", pos + 4);
      if (p == string::npos || value[p] != '#')
        continue;
      const size_t end = value.find_first_of(" \t\r\n'\")", p + 1);
      ids->insert(value.substr(p + 1, end == string::npos ? string::npos : end - p - 1));
    }
  }
  for (pugi::xml_node child : node.children())
    CollectUrlReferencedIds(child, ids);
}

// Content that is rendered somewhere else than where it sits in the tree: inside <defs>, <symbol>, paint servers,
// markers, masks and clip paths, or any element instantiated through <use>. It inherits properties from the place it
// is used, not from its DOM ancestors, so IsOverride() cannot tell whether an explicit default is redundant there.
bool IsReusedContent(pugi::xml_node node, const std::set<string>& referenced_ids) {
  for (pugi::xml_node n = node; n && n.type() == pugi::node_element; n = n.parent()) {
    const char* name = n.name();
    if (strcmp(name, "defs") == 0 || strcmp(name, "symbol") == 0 || strcmp(name, "pattern") == 0 ||
        strcmp(name, "marker") == 0 || strcmp(name, "mask") == 0 || strcmp(name, "clipPath") == 0)
      return true;
    const char* id = n.attribute("id").value();
    if (id[0] && referenced_ids.count(id))
      return true;
  }
  return false;
}

struct xml_vector_writer : pugi::xml_writer {
  vector<uint8_t> buf;

  void write(const void* data, size_t size) override {
    auto p = static_cast<const uint8_t*>(data);
    buf.insert(buf.end(), p, p + size);
  }
};
}  // namespace

size_t Xml::Leanify(size_t size_leanified /*= 0*/) {
  if (has_unresolved_entities_) {
    VerbosePrint("XML uses entities declared in a DTD, skip.");
    return Format::Leanify(size_leanified);
  }

  RemoveInsignificantWhitespace(doc_, false);

  // if the XML is fb2 file
  if (doc_.child("FictionBook")) {
    VerbosePrint("FB2 detected.");
    if (CanRecurse()) {
      pugi::xml_node root = doc_.child("FictionBook");

      // iterate through all binary element
      for (pugi::xml_node binary = root.child("binary"), next; binary; binary = next) {
        next = binary.next_sibling("binary");
        pugi::xml_attribute id = binary.attribute("id");
        if (id == nullptr || id.value() == nullptr || id.value()[0] == 0) {
          root.remove_child(binary);
          continue;
        }

        PrintFileName(id.value(), depth_ + 1);

        const char* base64_data = binary.child_value();
        if (base64_data == nullptr || base64_data[0] == 0) {
          VerbosePrint("No data found.");
          continue;
        }
        size_t base64_len = strlen(base64_data);
        // copy to a new location because base64_data is const
        vector<char> new_base64_data(base64_data, base64_data + base64_len + 1);

        size_t new_base64_len = Base64(new_base64_data.data(), base64_len, depth_).Leanify();

        if (new_base64_len < base64_len) {
          new_base64_data[new_base64_len] = 0;
          binary.text() = new_base64_data.data();
        }
      }
    }
  } else if (doc_.child("svg")) {
    VerbosePrint("SVG detected.");

    // pugixml decodes UTF-16, UTF-32 and ISO-8859-1 (encoding_ says which); any other declared encoding is kept as
    // bytes and must stay declared.
    const string declared = DeclaredEncoding(doc_);
    const bool decoded = encoding_ != pugi::encoding_utf8;
    if (GetOptions().svg.skip_non_utf8 && (decoded || !(declared.empty() || declared == "utf-8"))) {
      VerbosePrint("SVG is not in UTF-8, skip.");
      return Format::Leanify(size_leanified);
    }
    if (decoded && GetOptions().svg.force_utf8)
      encoding_ = pugi::encoding_utf8;
    // The declaration can go when the output needs none: UTF-8, or UTF-16, which is written with a BOM.
    const bool drop_declaration =
        encoding_ == pugi::encoding_utf8 ? decoded || declared.empty() || declared == "utf-8"
                                         : IsUtf16(encoding_) && (declared.empty() || declared == "utf-16");

    // remove XML declaration and doctype
    for (pugi::xml_node child = doc_.first_child(), next; child; child = next) {
      next = child.next_sibling();

      // A doctype with an internal subset ("[...]") may declare default attribute values; keep it.
      if ((child.type() == pugi::node_declaration && drop_declaration) ||
          (child.type() == pugi::node_doctype && strchr(child.value(), '[') == nullptr))
        doc_.remove_child(child);
    }

    std::set<string> referenced_ids;
    CollectReferencedIds(doc_, &referenced_ids);
    std::set<string> url_referenced_ids;
    CollectUrlReferencedIds(doc_, &url_referenced_ids);
    const bool has_style_sheet = HasStyleSheet(doc_);

    TraverseElements(doc_.child("svg"), [&](pugi::xml_node node) {
      const bool reused_content = IsReusedContent(node, referenced_ids);
      const bool positioned_text = IsPositionedTextElement(node.name());
      auto single_default_attrs_iter = kSingleDefaultAttributes.find(node.name());
      const map<string, string>* single_default_attrs = nullptr;
      if (single_default_attrs_iter != kSingleDefaultAttributes.end())
        single_default_attrs = &single_default_attrs_iter->second;

      for (pugi::xml_attribute attr = node.first_attribute(), next; attr; attr = next) {
        next = attr.next_attribute();

        string value = ShrinkSpace(attr.value());
        // Remove empty attribute
        if (value.empty()) {
          node.remove_attribute(attr);
          continue;
        }

        // the second parameter in preserveAspectRatio meet by default
        if (value.size() > 5 && strcmp(attr.name(), "preserveAspectRatio") == 0 &&
            value.substr(value.size() - 5) == " meet")
          value.resize(value.size() - 5);

        // Remove default attribute
        const bool is_position = strcmp(attr.name(), "x") == 0 || strcmp(attr.name(), "y") == 0;
        if (!reused_content && !has_style_sheet && !(positioned_text && is_position) &&
            IsDefaultAttribute(single_default_attrs, attr.name(), value)) {
          // Only remove it if it's not an override of a parent non-default attribute
          if (!IsOverride(node, attr.name(), value)) {
            node.remove_attribute(attr);
            continue;
          }
        }

        const string kDataURIMagic = "data:";
        if ((strcmp(attr.name(), "href") == 0 || strcmp(attr.name(), "xlink:href") == 0) &&
            value.size() > kDataURIMagic.size() &&
            memcmp(value.data(), kDataURIMagic.data(), kDataURIMagic.size()) == 0) {
          size_t new_size = DataURI(&value[0], value.size(), depth_, /*single_mode=*/true).Leanify();
          value.resize(new_size);
        }

        attr = value.c_str();
      }

      // remove empty text element and container element (unless something refers to it: an empty mask or
      // pattern still has an effect where it is used)
      const char* name = node.name();
      const char* id = node.attribute("id").value();
      const bool referenced = id[0] && (referenced_ids.count(id) || url_referenced_ids.count(id));
      if (node.first_child() == nullptr && !referenced) {
        if (strcmp(name, "text") == 0 || strcmp(name, "tspan") == 0 || strcmp(name, "a") == 0 ||
            strcmp(name, "defs") == 0 || strcmp(name, "g") == 0 || strcmp(name, "marker") == 0 ||
            strcmp(name, "mask") == 0 || strcmp(name, "missing-glyph") == 0 || strcmp(name, "pattern") == 0 ||
            strcmp(name, "switch") == 0 || strcmp(name, "symbol") == 0) {
          node.parent().remove_child(node);
          return;
        }
      }

      if (strcmp(name, "tref") == 0 && node.attribute("xlink:href").empty()) {
        node.parent().remove_child(node);
        return;
      }

      if (strcmp(name, "metadata") == 0) {
        node.parent().remove_child(node);
        return;
      }
    });
  }

  // print leanified XML to memory
  xml_vector_writer writer;
  // UTF-16 and UTF-32 need their BOM: without it (and with no declaration) a reader assumes UTF-8.
  const bool bom = IsUtf16(encoding_) || encoding_ == pugi::encoding_utf32_le || encoding_ == pugi::encoding_utf32_be;
  doc_.save(writer, nullptr, pugi::format_raw | pugi::format_no_declaration | (bom ? pugi::format_write_bom : 0),
            encoding_);
  fp_ -= size_leanified;
  if (writer.buf.size() < size_) {
    size_ = writer.buf.size();
    memcpy(fp_, writer.buf.data(), size_);
  } else {
    memmove(fp_, fp_ + size_leanified, size_);
  }
  return size_;
}
