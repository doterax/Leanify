#include "pdf_linearize.h"

#include <algorithm>
#include <set>

#include "pdf_reader.h"

namespace pdf {

namespace {

// Where an object goes (Annex F parts), in order of precedence: when several users reach an object, the earliest
// part any of them needs it in wins, and an object two pages use becomes shared.
enum Category {
  kRoot,              // part 4: the catalog
  kOpenDocument,      // part 4: what opening the document needs (/OpenAction, /AcroForm, ...)
  kFirstPageShared,   // part 6: first page, also used by other pages
  kFirstPagePrivate,  // part 6
  kOtherPageShared,   // part 8
  kOtherPagePrivate,  // part 7, with its page
  kThumbnailShared,   // part 9
  kThumbnailPrivate,  // part 9
  kPagesTree,         // part 9
  kOutlinesDict,      // part 6 with /PageMode /UseOutlines, else part 9
  kOutlines,          // with the outlines dictionary
  kOther,             // part 9
};

struct Placement {
  Category category = kOther;
  int page = -1;  // for page and thumbnail categories: the (lowest) page that uses the object
};

// What reaches an object: a page, a page's thumbnail, a catalog key, a trailer key or the catalog itself.
struct User {
  Category category = kOther;
  int page = -1;
  bool IsPage() const { return category == kFirstPagePrivate || category == kOtherPagePrivate; }
};

User PageUser(int page) {
  return { page == 0 ? kFirstPagePrivate : kOtherPagePrivate, page };
}

User CatalogKeyUser(const std::string& key) {
  if (key == "ViewerPreferences" || key == "PageMode" || key == "Threads" || key == "OpenAction" || key == "AcroForm")
    return { kOpenDocument };
  if (key == "Outlines")
    return { kOutlines };
  if (key == "Pages")
    return { kPagesTree };
  return { kOther };
}

void Update(Placement* p, const User& user, bool top) {
  Placement other{ user.category, -1 };
  if (user.IsPage() || user.category == kThumbnailPrivate)
    other.page = user.page;
  else if (top && user.category == kOutlines)
    other.category = kOutlinesDict;
  const Category lo = std::min(p->category, other.category), hi = std::max(p->category, other.category);
  const int this_page = p->page;
  p->page = (this_page < 0 || other.page < 0) ? std::max(this_page, other.page) : std::min(this_page, other.page);
  if (lo <= kFirstPageShared) {
    p->category = lo;
  } else if (lo == kFirstPagePrivate) {
    p->category = (hi == kOtherPagePrivate || hi == kOtherPageShared) ? kFirstPageShared : kFirstPagePrivate;
  } else if (lo == kOtherPagePrivate) {
    p->category = (hi == kOtherPagePrivate && this_page != other.page) ? kOtherPageShared : kOtherPagePrivate;
  } else if (lo == kThumbnailPrivate) {
    p->category = (hi == kThumbnailPrivate && this_page != other.page) ? kThumbnailShared : kThumbnailPrivate;
  } else {
    p->category = lo;
  }
}

template <typename F>
void ForEachRef(const Object& o, F&& f) {
  if (o.type == Type::kRef) {
    f(o);
  } else if (o.type == Type::kArray) {
    for (const auto& item : o.array)
      ForEachRef(item, f);
  } else if (o.type == Type::kDict) {
    for (const auto& entry : o.dict)
      ForEachRef(entry.value, f);
  }
}

using Index = std::map<ObjectKey, size_t>;

// Assigns every unit (an object written on its own, or an object stream with its members) a placement by walking
// from each page, each trailer key and each catalog key. A walk from a page doesn't enter other pages or the page tree;
// a page's /Thumb is walked as that page's thumbnail.
class Categorizer {
 public:
  Categorizer(const std::vector<OutObject>& objects, const Index& index, const std::vector<size_t>& unit_of,
              size_t units, size_t pages)
      : placements(units), page_units(pages), objects_(objects), index_(index), unit_of_(unit_of) {}

  void Visit(const User& user, const Object& start) {
    struct Frame {
      const Object* value;
      User user;
      bool top;
    };
    std::vector<bool> visited(objects_.size(), false);
    std::vector<Frame> stack = { { &start, user, true } };
    while (!stack.empty()) {
      const Frame f = stack.back();
      stack.pop_back();
      const Object* value = f.value;
      bool is_page = false, is_stream = false;
      if (value->type == Type::kRef) {
        auto it = index_.find({ value->num, value->gen });
        if (it == index_.end() || visited[it->second])
          continue;
        visited[it->second] = true;
        const OutObject& obj = objects_[it->second];
        is_stream = obj.is_stream;
        if (!is_stream) {
          const Object* type = obj.value.Find("Type");
          if (type && type->IsName("Page")) {
            is_page = true;
            if (!f.top)
              continue;
          } else if (user.IsPage() && type && type->IsName("Pages")) {
            continue;
          }
        }
        const size_t unit = unit_of_[it->second];
        Update(&placements[unit], f.user, f.top);
        if (f.user.IsPage())
          page_units[f.user.page].push_back(unit);
        value = &obj.value;
      }
      if (value->type == Type::kArray) {
        for (auto it = value->array.rbegin(); it != value->array.rend(); ++it)
          stack.push_back({ &*it, f.user, false });
      } else if (value->type == Type::kDict) {
        for (auto it = value->dict.rbegin(); it != value->dict.rend(); ++it) {
          if (it->value.type == Type::kNull || (is_page && it->key == "Parent") || (is_stream && it->key == "Length"))
            continue;
          if (is_page && it->key == "Thumb")
            stack.push_back({ &it->value, User{ kThumbnailPrivate, f.user.page }, false });
          else
            stack.push_back({ &it->value, f.user, false });
        }
      }
    }
  }

  std::vector<Placement> placements;
  std::vector<std::vector<size_t>> page_units;  // per page: every unit its walk reached

 private:
  const std::vector<OutObject>& objects_;
  const Index& index_;
  const std::vector<size_t>& unit_of_;
};

// The page objects in page order. Fails on anything but a tree of indirect /Pages and /Page dictionaries, and on
// /Pages nodes carrying inheritable page attributes.
bool CollectPages(const std::vector<OutObject>& objects, const Index& index, const Object& pages_ref,
                  std::vector<size_t>* pages, std::string* reason) {
  struct Item {
    const Object* ref;
    int depth;
  };
  std::set<size_t> seen;
  std::vector<Item> stack = { { &pages_ref, 0 } };
  while (!stack.empty()) {
    const Item item = stack.back();
    stack.pop_back();
    auto it = item.ref->type == Type::kRef ? index.find({ item.ref->num, item.ref->gen }) : index.end();
    if (it == index.end() || !seen.insert(it->second).second || item.depth > 64) {
      *reason = "malformed page tree";
      return false;
    }
    const OutObject& node = objects[it->second];
    const Object* type = node.value.Find("Type");
    if (node.is_stream || node.value.type != Type::kDict || !type) {
      *reason = "malformed page tree";
      return false;
    }
    if (type->IsName("Page")) {
      pages->push_back(it->second);
      continue;
    }
    const Object* kids = node.value.Find("Kids");
    if (!type->IsName("Pages") || !kids || kids->type != Type::kArray) {
      *reason = "malformed page tree";
      return false;
    }
    for (const char* key : { "Resources", "MediaBox", "CropBox", "Rotate" }) {
      if (node.value.Find(key)) {
        *reason = "pages inherit attributes from the page tree";
        return false;
      }
    }
    for (auto kid = kids->array.rbegin(); kid != kids->array.rend(); ++kid)
      stack.push_back({ &*kid, item.depth + 1 });
  }
  if (pages->empty()) {
    *reason = "no pages";
    return false;
  }
  return true;
}

class BitWriter {
 public:
  void Write(uint64_t value, int bits) {
    for (int b = bits - 1; b >= 0; b--) {
      cur_ = (cur_ << 1) | ((value >> b) & 1);
      if (++n_ == 8) {
        out.push_back(static_cast<uint8_t>(cur_));
        cur_ = 0;
        n_ = 0;
      }
    }
  }
  // Each table, and each array of per-item values, starts on a byte boundary.
  void Flush() {
    if (n_ != 0)
      Write(0, 8 - n_);
  }
  std::vector<uint8_t> out;

 private:
  unsigned cur_ = 0;
  int n_ = 0;
};

class BitReader {
 public:
  explicit BitReader(const std::vector<uint8_t>& data, size_t byte_offset = 0)
      : data_(data), bit_(byte_offset * 8) {}
  bool Read(int bits, uint64_t* value) {
    *value = 0;
    if (bits < 0 || bits > 32 || bit_ > data_.size() * 8 || static_cast<size_t>(bits) > data_.size() * 8 - bit_)
      return false;
    for (int i = 0; i < bits; i++, bit_++)
      *value = (*value << 1) | ((data_[bit_ / 8] >> (7 - bit_ % 8)) & 1);
    return true;
  }
  void Align() { bit_ = (bit_ + 7) / 8 * 8; }

 private:
  const std::vector<uint8_t>& data_;
  size_t bit_;
};

int Bits(uint64_t value) {
  int n = 0;
  while (value) {
    n++;
    value >>= 1;
  }
  return n;
}

std::string Padded10(uint64_t value) {
  std::string s = std::to_string(value);
  return std::string(s.size() < 10 ? 10 - s.size() : 0, '0') + s;
}

// Pads a section ending in '\n' to |size| bytes with spaces before that newline.
void PadTo(std::string* s, size_t size) {
  if (s->size() < size)
    s->insert(s->size() - 1, size - s->size(), ' ');
}

}  // namespace

bool WriteLinearized(const std::string& version, const std::vector<OutObject>& objects, const Object& trailer,
                     const LinearizeOptions& options, std::string* out, std::map<ObjectKey, ObjectKey>* renumber,
                     size_t* added, std::string* reason) {
  auto fail = [reason](const char* why) {
    *reason = why;
    return false;
  };
  if (options.object_streams && !options.compress)
    return fail("object streams need a compressor");

  Index index;
  std::vector<size_t> order;  // object indices by (number, generation)
  for (size_t i = 0; i < objects.size(); i++)
    index[{ objects[i].num, objects[i].gen }] = i;
  for (const auto& [key, i] : index)
    order.push_back(i);
  bool dangling = false;
  auto check_ref = [&](const Object& ref) { dangling |= !index.count({ ref.num, ref.gen }); };
  for (const OutObject& obj : objects)
    ForEachRef(obj.value, check_ref);
  ForEachRef(trailer, check_ref);
  // A renumbered reference to a missing object could hit an object that exists.
  if (dangling)
    return fail("references to missing objects");

  const Object* root_ref = trailer.Find("Root");
  if (!root_ref || root_ref->type != Type::kRef || !index.count({ root_ref->num, root_ref->gen }))
    return fail("no document catalog");
  const size_t root = index.at({ root_ref->num, root_ref->gen });
  const Object& catalog = objects[root].value;
  if (objects[root].is_stream || catalog.type != Type::kDict || !catalog.Find("Pages"))
    return fail("no page tree");
  std::vector<size_t> pages;
  if (!CollectPages(objects, index, *catalog.Find("Pages"), &pages, reason))
    return false;
  const size_t npages = pages.size();
  std::vector<bool> is_page(objects.size(), false);
  for (size_t p : pages)
    is_page[p] = true;
  const Object* outlines = catalog.Find("Outlines");
  if (outlines && outlines->type == Type::kDict)
    return fail("direct /Outlines");
  const Object* page_mode = catalog.Find("PageMode");
  const bool outlines_first = page_mode && page_mode->IsName("UseOutlines") && outlines &&
                              outlines->type != Type::kNull;

  std::vector<Object> page_refs(npages);
  for (size_t k = 0; k < npages; k++) {
    page_refs[k].type = Type::kRef;
    page_refs[k].num = objects[pages[k]].num;
    page_refs[k].gen = objects[pages[k]].gen;
  }
  auto categorize = [&](const std::vector<size_t>& unit_of, size_t units) {
    Categorizer c(objects, index, unit_of, units, npages);
    for (size_t k = 0; k < npages; k++)
      c.Visit(PageUser(static_cast<int>(k)), page_refs[k]);
    for (const auto& entry : trailer.dict)
      if (entry.key != "Root" && entry.value.type != Type::kNull)
        c.Visit(User{ kOther }, entry.value);
    for (const auto& entry : catalog.dict)
      if (entry.value.type != Type::kNull)
        c.Visit(CatalogKeyUser(entry.key), entry.value);
    Update(&c.placements[unit_of[root]], User{ kRoot }, true);
    for (auto& units_of_page : c.page_units) {
      std::sort(units_of_page.begin(), units_of_page.end());
      units_of_page.erase(std::unique(units_of_page.begin(), units_of_page.end()), units_of_page.end());
    }
    return c;
  };

  // Object streams: objects are first placed one by one, then grouped by where they go (per page for pages' private
  // and shared objects) so that each stream belongs to one part.
  std::vector<std::vector<size_t>> streams;
  std::vector<int> stream_of(objects.size(), -1);
  if (options.object_streams) {
    std::vector<size_t> identity(objects.size());
    for (size_t i = 0; i < identity.size(); i++)
      identity[i] = i;
    const Categorizer single = categorize(identity, objects.size());
    std::map<std::pair<int, int>, std::vector<size_t>> groups;
    for (size_t i : order) {
      if (objects[i].is_stream || i == root || is_page[i])
        continue;
      const Placement& p = single.placements[i];
      std::pair<int, int> group = { 6, 0 };
      if (p.category <= kOpenDocument)
        group = { 0, 0 };
      else if (p.category <= kFirstPagePrivate)
        group = { 1, 0 };
      else if (p.category == kOtherPageShared)
        group = { 2, p.page };
      else if (p.category == kOtherPagePrivate)
        group = { 3, p.page };
      else if (p.category <= kThumbnailPrivate)
        group = { 4, 0 };
      else if (p.category == kOutlinesDict || p.category == kOutlines)
        group = { 5, 0 };
      groups[group].push_back(i);
    }
    for (const auto& [group, members] : groups) {
      for (size_t start = 0; start < members.size(); start += options.objects_per_stream) {
        const size_t end = std::min(members.size(), start + options.objects_per_stream);
        if (end - start < 2)
          continue;  // a stream of one object only adds bytes
        for (size_t m = start; m < end; m++)
          stream_of[members[m]] = static_cast<int>(streams.size());
        streams.emplace_back(members.begin() + start, members.begin() + end);
      }
    }
  }

  // Units: objects written on their own (by number), then the object streams.
  struct Unit {
    int object = -1;
    int stream = -1;
  };
  std::vector<Unit> units;
  std::vector<size_t> unit_of(objects.size());
  for (size_t i : order) {
    if (stream_of[i] < 0) {
      unit_of[i] = units.size();
      units.push_back({ static_cast<int>(i), -1 });
    }
  }
  for (size_t s = 0; s < streams.size(); s++) {
    for (size_t m : streams[s])
      unit_of[m] = units.size();
    units.push_back({ -1, static_cast<int>(s) });
  }
  const Categorizer c = categorize(unit_of, units.size());

  // Parts, in file order.
  std::vector<size_t> part4 = { unit_of[root] }, part6 = { unit_of[pages[0]] }, part7, part8, part9;
  std::vector<size_t> open_document, first_private, first_shared, outlines_dict, outlines_rest, pages_tree,
      thumbs_shared, other;
  std::vector<std::vector<size_t>> page_private(npages), thumb_private(npages);
  std::vector<bool> is_page_unit(units.size(), false);
  for (size_t k = 0; k < npages; k++) {
    const Placement& p = c.placements[unit_of[pages[k]]];
    if (p.category != PageUser(static_cast<int>(k)).category || (k > 0 && p.page != static_cast<int>(k)))
      return fail("a page object is used by another page");
    is_page_unit[unit_of[pages[k]]] = true;
  }
  for (size_t u = 0; u < units.size(); u++) {
    if (u == unit_of[root] || is_page_unit[u])
      continue;
    const Placement& p = c.placements[u];
    switch (p.category) {
      case kRoot:
      case kOpenDocument: open_document.push_back(u); break;
      case kFirstPageShared: first_shared.push_back(u); break;
      case kFirstPagePrivate: first_private.push_back(u); break;
      case kOtherPageShared: part8.push_back(u); break;
      case kOtherPagePrivate:
        if (p.page <= 0 || static_cast<size_t>(p.page) >= npages)
          return fail("inconsistent page placement");
        page_private[p.page].push_back(u);
        break;
      case kThumbnailShared: thumbs_shared.push_back(u); break;
      case kThumbnailPrivate:
        if (p.page < 0 || static_cast<size_t>(p.page) >= npages)
          return fail("inconsistent page placement");
        thumb_private[p.page].push_back(u);
        break;
      case kPagesTree: pages_tree.push_back(u); break;
      case kOutlinesDict: outlines_dict.push_back(u); break;
      case kOutlines: outlines_rest.push_back(u); break;
      case kOther: other.push_back(u); break;
    }
  }
  auto append = [](std::vector<size_t>* to, const std::vector<size_t>& from) {
    to->insert(to->end(), from.begin(), from.end());
  };
  std::vector<size_t> outline_units = outlines_dict;
  append(&outline_units, outlines_rest);
  append(&part4, open_document);
  append(&part6, first_private);
  append(&part6, first_shared);
  if (outlines_first)
    append(&part6, outline_units);
  for (size_t k = 1; k < npages; k++) {
    part7.push_back(unit_of[pages[k]]);
    append(&part7, page_private[k]);
  }
  append(&part9, pages_tree);
  for (const auto& t : thumb_private)
    append(&part9, t);
  append(&part9, thumbs_shared);
  if (!outlines_first)
    append(&part9, outline_units);
  append(&part9, other);
  if (part4.size() + part6.size() + part7.size() + part8.size() + part9.size() != units.size())
    return fail("objects placed more or less than once");

  // Numbers: the second half (parts 7-9, then its xref stream and compressed objects) from 1, then the first half
  // (linearization dictionary, its xref stream, part 4, hint stream, part 6, compressed objects).
  std::vector<uint32_t> unit_num(units.size()), obj_num(objects.size());
  uint32_t next = 1;
  auto number = [&](const std::vector<size_t>& part) {
    for (size_t u : part)
      unit_num[u] = next++;
  };
  auto number_members = [&](const std::vector<size_t>& part) {
    for (size_t u : part)
      if (units[u].stream >= 0)
        for (size_t m : streams[units[u].stream])
          obj_num[m] = next++;
  };
  const bool xref_streams = !streams.empty();
  number(part7);
  number(part8);
  number(part9);
  const uint32_t xref2_num = xref_streams ? next++ : 0;
  number_members(part7);
  number_members(part8);
  number_members(part9);
  const uint32_t second_size = next;
  const uint32_t first_start = next;
  const uint32_t lin_num = next++;
  const uint32_t xref1_num = xref_streams ? next++ : 0;
  number(part4);
  const uint32_t hint_num = next++;
  number(part6);
  number_members(part4);
  number_members(part6);
  const uint32_t first_size = next;
  for (size_t i = 0; i < objects.size(); i++)
    if (stream_of[i] < 0)
      obj_num[i] = unit_num[unit_of[i]];

  auto renumbered = [&](Object value) {
    std::vector<Object*> todo = { &value };
    while (!todo.empty()) {
      Object* o = todo.back();
      todo.pop_back();
      if (o->type == Type::kRef) {
        o->num = obj_num[index.at({ o->num, o->gen })];
        o->gen = 0;
      }
      for (auto& item : o->array)
        todo.push_back(&item);
      for (auto& entry : o->dict)
        todo.push_back(&entry.value);
    }
    return value;
  };

  std::vector<std::string> bytes(units.size());
  std::map<uint32_t, XrefRow> compressed_rows;
  for (size_t u = 0; u < units.size(); u++) {
    if (units[u].object >= 0) {
      const OutObject& obj = objects[units[u].object];
      WriteIndirect(unit_num[u], 0, renumbered(obj.value), obj.is_stream, obj.data, obj.size, &bytes[u]);
    } else {
      const std::vector<size_t>& members = streams[units[u].stream];
      std::vector<Object> values;
      for (size_t m : members)
        values.push_back(renumbered(objects[m].value));
      std::vector<std::pair<uint32_t, const Object*>> list;
      for (size_t k = 0; k < members.size(); k++) {
        list.emplace_back(obj_num[members[k]], &values[k]);
        compressed_rows[obj_num[members[k]]] = { 2, unit_num[u], k };
      }
      bytes[u] = ObjectStreamObject(unit_num[u], list, options.compress);
    }
  }
  const Object out_trailer = renumbered(trailer);

  const std::string header = FileHeader(version);
  std::vector<size_t> offset(units.size());  // as if the hint stream weren't there (Annex F: hint table offsets)
  std::vector<const std::vector<size_t>*> after_hint = { &part6, &part7, &part8, &part9 };
  auto group_length = [&](const std::vector<size_t>& part, size_t from, size_t count) {
    uint64_t n = 0;
    for (size_t k = from; k < from + count; k++)
      n += bytes[part[k]].size();
    return n;
  };

  // Hint tables, from the layout without the hint stream.
  std::vector<size_t> shared_index(units.size(), SIZE_MAX);
  std::vector<size_t> shared_units = part6;
  append(&shared_units, part8);
  for (size_t k = 0; k < shared_units.size(); k++)
    shared_index[shared_units[k]] = k;
  std::vector<std::vector<size_t>> page_group(npages);  // part 6 for the first page, page + private ones for others
  page_group[0] = part6;
  for (size_t k = 1; k < npages; k++) {
    page_group[k] = { unit_of[pages[k]] };
    append(&page_group[k], page_private[k]);
  }
  std::vector<std::vector<uint64_t>> page_shared(npages);
  for (size_t k = 1; k < npages; k++) {
    for (size_t u : c.page_units[k]) {
      const Category cat = c.placements[u].category;
      if (cat == kFirstPageShared || cat == kOtherPageShared)
        page_shared[k].push_back(shared_index[u]);
    }
    std::sort(page_shared[k].begin(), page_shared[k].end());
  }

  auto hint_stream = [&](std::string* object, bool* fits) {
    *fits = true;
    auto field = [&](BitWriter& w, uint64_t value, int bits) {
      if (bits >= 32 && value > UINT32_MAX)
        *fits = false;
      w.Write(value, bits);
    };
    BitWriter w;
    // Page offset hint table (Table F.3, F.4).
    uint64_t min_n = UINT64_MAX, max_n = 0, min_len = UINT64_MAX, max_len = 0, max_shared = 0;
    std::vector<uint64_t> len(npages);
    for (size_t k = 0; k < npages; k++) {
      len[k] = group_length(page_group[k], 0, page_group[k].size());
      min_n = std::min<uint64_t>(min_n, page_group[k].size());
      max_n = std::max<uint64_t>(max_n, page_group[k].size());
      min_len = std::min(min_len, len[k]);
      max_len = std::max(max_len, len[k]);
      max_shared = std::max<uint64_t>(max_shared, page_shared[k].size());
    }
    const int bits_n = Bits(max_n - min_n), bits_len = Bits(max_len - min_len), bits_shared = Bits(max_shared);
    const int bits_id = Bits(shared_units.size());
    field(w, min_n, 32);
    field(w, offset[part6[0]], 32);
    field(w, bits_n, 16);
    field(w, min_len, 32);
    field(w, bits_len, 16);
    field(w, 0, 32);  // least content stream offset: 0, as Acrobat writes it (implementation note 127)
    field(w, 0, 16);
    field(w, min_len, 32);  // content stream length: the page length
    field(w, bits_len, 16);
    field(w, bits_shared, 16);
    field(w, bits_id, 16);
    field(w, 0, 16);  // numerators: not computed
    field(w, 4, 16);  // denominator
    for (size_t k = 0; k < npages; k++)
      field(w, page_group[k].size() - min_n, bits_n);
    w.Flush();
    for (size_t k = 0; k < npages; k++)
      field(w, len[k] - min_len, bits_len);
    w.Flush();
    for (size_t k = 0; k < npages; k++)
      field(w, page_shared[k].size(), bits_shared);
    w.Flush();
    for (size_t k = 0; k < npages; k++)
      for (uint64_t id : page_shared[k])
        field(w, id, bits_id);
    w.Flush();
    for (size_t k = 0; k < npages; k++)
      field(w, len[k] - min_len, bits_len);
    w.Flush();
    const size_t shared_table = w.out.size();

    // Shared object hint table (Table F.5, F.6): every part 6 object, then every part 8 object, one per group.
    uint64_t min_glen = UINT64_MAX, max_glen = 0;
    for (size_t u : shared_units) {
      min_glen = std::min<uint64_t>(min_glen, bytes[u].size());
      max_glen = std::max<uint64_t>(max_glen, bytes[u].size());
    }
    const int bits_glen = Bits(max_glen - min_glen);
    field(w, part8.empty() ? 0 : unit_num[part8[0]], 32);
    field(w, part8.empty() ? 0 : offset[part8[0]], 32);
    field(w, part6.size(), 32);
    field(w, shared_units.size(), 32);
    field(w, 0, 16);  // objects per group - 1: always 0 bits
    field(w, min_glen, 32);
    field(w, bits_glen, 16);
    for (size_t u : shared_units)
      field(w, bytes[u].size() - min_glen, bits_glen);
    w.Flush();
    for (size_t k = 0; k < shared_units.size(); k++)
      field(w, 0, 1);  // no MD5 signatures
    w.Flush();

    // Outline hint table (Table F.9).
    size_t outline_table = 0;
    if (!outline_units.empty()) {
      outline_table = w.out.size();
      field(w, unit_num[outline_units[0]], 32);
      field(w, offset[outline_units[0]], 32);
      field(w, outline_units.size(), 32);
      field(w, group_length(outline_units, 0, outline_units.size()), 32);
    }

    Object dict;
    dict.type = Type::kDict;
    std::vector<uint8_t> data = w.out;
    if (options.compress) {
      data = options.compress(w.out.data(), w.out.size());
      dict.Set("Filter", Object::Name("FlateDecode"));
    }
    dict.Set("Length", Object::Number(data.size()));
    dict.Set("S", Object::Number(shared_table));
    if (!outline_units.empty())
      dict.Set("O", Object::Number(outline_table));
    object->clear();
    WriteIndirect(hint_num, 0, dict, true, data.data(), data.size(), object);
  };

  // The linearization dictionary and the first-page cross-reference section come before everything they describe:
  // reserve room for them, lay the file out, and grow the reservation until their real text fits.
  size_t reserve_lin = 0, reserve_xref1 = 0;
  for (int attempt = 0;; attempt++) {
    if (attempt == 32)
      return fail("layout does not converge");
    const size_t lin_offset = header.size();
    const size_t xref1_offset = lin_offset + reserve_lin;
    size_t pos = xref1_offset + reserve_xref1;
    for (size_t u : part4) {
      offset[u] = pos;
      pos += bytes[u].size();
    }
    const size_t hint_offset = pos;
    for (const auto* part : after_hint) {
      for (size_t u : *part) {
        offset[u] = pos;
        pos += bytes[u].size();
      }
    }
    std::string hint;
    bool fits = true;
    hint_stream(&hint, &fits);
    if (!fits)
      return fail("file too large for hint tables");
    const size_t shift = hint.size();
    auto real = [&](size_t u) { return offset[u] + (offset[u] >= hint_offset ? shift : 0); };
    const size_t xref2_offset = pos + shift;

    // Main cross-reference section: objects 0 to second_size - 1.
    std::string xref2;
    size_t space_before_zero = 0;
    if (xref_streams) {
      std::map<uint32_t, XrefRow> rows = { { 0, {} }, { xref2_num, { 1, xref2_offset, 0 } } };
      for (const auto* part : { &part7, &part8, &part9 })
        for (size_t u : *part)
          rows[unit_num[u]] = { 1, real(u), 0 };
      for (const auto& [num, row] : compressed_rows)
        if (num < second_size)
          rows[num] = row;
      Object no_keys;
      no_keys.type = Type::kDict;
      xref2 = XrefStreamObject(xref2_num, rows, second_size, no_keys, options.compress);
      space_before_zero = xref2_offset - 1;
    } else {
      std::vector<size_t> by_num(second_size, 0);
      for (const auto* part : { &part7, &part8, &part9 })
        for (size_t u : *part)
          by_num[unit_num[u]] = real(u);
      xref2 = "xref\n0 " + std::to_string(second_size);
      space_before_zero = xref2_offset + xref2.size();
      xref2 += "\n0000000000 65535 f \n";
      for (uint32_t n = 1; n < second_size; n++)
        xref2 += Padded10(by_num[n]) + " 00000 n \n";
      xref2 += "trailer\n<</Size " + std::to_string(second_size) + ">>\n";
    }
    xref2 += "startxref\n" + std::to_string(xref1_offset) + "\n%%EOF\n";
    const size_t file_size = xref2_offset + xref2.size();
    const size_t first_page_end = real(part6.back()) + bytes[part6.back()].size();
    if (file_size > UINT32_MAX)
      return fail("file too large for hint tables");

    std::string lin = std::to_string(lin_num) + " 0 obj\n<< /Linearized 1 /L " + std::to_string(file_size) +
                      " /H [ " + std::to_string(hint_offset) + ' ' + std::to_string(shift) + " ] /O " +
                      std::to_string(unit_num[part6[0]]) + " /E " + std::to_string(first_page_end) + " /N " +
                      std::to_string(npages) + " /T " + std::to_string(space_before_zero) + " >>\nendobj\n";

    // First-page cross-reference section: the first half's objects, with the full trailer and /Prev.
    std::string xref1;
    if (xref_streams) {
      std::map<uint32_t, XrefRow> rows = { { lin_num, { 1, lin_offset, 0 } },
                                           { xref1_num, { 1, xref1_offset, 0 } },
                                           { hint_num, { 1, hint_offset, 0 } } };
      for (const auto* part : { &part4, &part6 })
        for (size_t u : *part)
          rows[unit_num[u]] = { 1, real(u), 0 };
      for (const auto& [num, row] : compressed_rows)
        if (num >= first_start)
          rows[num] = row;
      Object extra = out_trailer;
      extra.Set("Prev", Object::Number(xref2_offset));
      xref1 = XrefStreamObject(xref1_num, rows, first_size, extra, options.compress);
    } else {
      std::vector<size_t> by_num(first_size, 0);
      by_num[lin_num] = lin_offset;
      by_num[hint_num] = hint_offset;
      for (const auto* part : { &part4, &part6 })
        for (size_t u : *part)
          by_num[unit_num[u]] = real(u);
      xref1 = "xref\n" + std::to_string(first_start) + ' ' + std::to_string(first_size - first_start) + '\n';
      for (uint32_t n = first_start; n < first_size; n++)
        xref1 += Padded10(by_num[n]) + " 00000 n \n";
      Object t;
      t.type = Type::kDict;
      t.Set("Size", Object::Number(first_size));
      for (const auto& entry : out_trailer.dict)
        if (!t.Find(entry.key))
          t.Set(entry.key, entry.value);
      t.Set("Prev", Object::Number(xref2_offset));
      xref1 += "trailer\n";
      Serialize(t, &xref1);
      xref1 += "\nstartxref\n0\n%%EOF\n";
    }

    if (lin.size() > reserve_lin || xref1.size() > reserve_xref1) {
      reserve_lin = std::max(reserve_lin, lin.size());
      reserve_xref1 = std::max(reserve_xref1, xref1.size());
      continue;
    }
    PadTo(&lin, reserve_lin);
    PadTo(&xref1, reserve_xref1);
    *out = header + lin + xref1;
    for (size_t u : part4)
      *out += bytes[u];
    *out += hint;
    for (const auto* part : after_hint)
      for (size_t u : *part)
        *out += bytes[u];
    *out += xref2;
    if (out->size() != file_size)
      return fail("layout mismatch");
    break;
  }

  renumber->clear();
  for (size_t i = 0; i < objects.size(); i++)
    (*renumber)[{ objects[i].num, objects[i].gen }] = { obj_num[i], 0 };
  *added = 2 + streams.size() + (xref_streams ? 2 : 0);
  return true;
}

bool CheckLinearization(const std::string& data, std::string* reason) {
  auto fail = [reason](const std::string& why) {
    *reason = why;
    return false;
  };
  const uint8_t* d = reinterpret_cast<const uint8_t*>(data.data());
  Reader r(d, data.size());
  if (!r.Open() || !r.linearized())
    return fail("not linearized");

  // Linearization parameter dictionary: the first object.
  Lexer lx(d, data.size(), 0);
  lx.SkipWhitespaceAndComments();
  uint64_t num = 0, gen = 0;
  Object lin;
  if (!lx.ReadUInt(&num) || !lx.ReadUInt(&gen) || !lx.ReadKeyword("obj") || !lx.ReadObject(&lin))
    return fail("no linearization dictionary");
  uint64_t L = 0, O = 0, E = 0, N = 0, T = 0, H0 = 0, H1 = 0;
  auto get = [&lin](const char* key, uint64_t* v) { return lin.Find(key) && lin.Find(key)->GetUInt(v); };
  const Object* h = lin.Find("H");
  if (!get("L", &L) || !get("O", &O) || !get("E", &E) || !get("N", &N) || !get("T", &T) || !h ||
      h->type != Type::kArray || h->array.size() != 2 || !h->array[0].GetUInt(&H0) || !h->array[1].GetUInt(&H1))
    return fail("bad linearization dictionary");
  if (L != data.size())
    return fail("/L is not the file size");

  // Pages, in order.
  std::vector<uint32_t> pages;
  {
    const Object* root = r.trailer().Find("Root");
    LoadedObject catalog;
    bool found = false;
    if (!root || root->type != Type::kRef || !r.Load(root->num, root->gen, &catalog, &found) || !found ||
        !catalog.value.Find("Pages"))
      return fail("no page tree");
    std::vector<Object> stack = { *catalog.value.Find("Pages") };
    std::set<uint32_t> seen;
    while (!stack.empty()) {
      const Object ref = stack.back();
      stack.pop_back();
      LoadedObject node;
      if (ref.type != Type::kRef || !seen.insert(ref.num).second || seen.size() > r.InUseCount() ||
          !r.Load(ref.num, ref.gen, &node, &found) || !found)
        return fail("bad page tree");
      const Object* kids = node.value.Find("Kids");
      if (node.value.Find("Type") && node.value.Find("Type")->IsName("Page")) {
        pages.push_back(ref.num);
      } else if (kids && kids->type == Type::kArray) {
        for (auto kid = kids->array.rbegin(); kid != kids->array.rend(); ++kid)
          stack.push_back(*kid);
      } else {
        return fail("bad page tree");
      }
    }
  }
  if (pages.empty() || N != pages.size() || O != pages[0])
    return fail("/N or /O mismatch");

  // Position and length of objects written at an offset.
  auto span = [&](uint64_t n, uint64_t* offset, uint64_t* length) {
    uint32_t stream = 0;
    LoadedObject obj;
    bool found = false;
    if (n == 0 || n > UINT32_MAX || !r.Location(static_cast<uint32_t>(n), offset, &stream) || stream != 0 ||
        !r.Load(static_cast<uint32_t>(n), 0, &obj, &found) || !found)
      return false;
    *length = obj.end - *offset;
    return true;
  };
  // Total length of |count| objects numbered from |first|, which must follow each other in the file from |*offset|.
  auto run = [&](uint64_t first, uint64_t count, uint64_t* offset, uint64_t* length) {
    *length = 0;
    if (count == 0 || count > r.InUseCount())
      return false;
    for (uint64_t k = 0; k < count; k++) {
      uint64_t off = 0, len = 0;
      if (!span(first + k, &off, &len))
        return false;
      if (k == 0)
        *offset = off;
      else if (off != *offset + *length)
        return false;
      *length += len;
    }
    return true;
  };

  // Hint stream: the object at H0, H1 bytes long.
  Lexer hx(d, data.size(), H0);
  uint64_t hint_num = 0, hint_gen = 0, hint_off = 0, hint_len = 0;
  LoadedObject hint_obj;
  bool found = false;
  std::vector<uint8_t> hint;
  if (H0 >= data.size() || !hx.ReadUInt(&hint_num) || !hx.ReadUInt(&hint_gen) || !span(hint_num, &hint_off, &hint_len) ||
      hint_off != H0 || hint_len != H1 || !r.Load(static_cast<uint32_t>(hint_num), 0, &hint_obj, &found) ||
      !hint_obj.is_stream || !DecodeStream(hint_obj.value, hint_obj.data, hint_obj.size, &hint))
    return fail("bad hint stream");
  uint64_t S = 0, outline_pos = 0;
  if (!hint_obj.value.Find("S") || !hint_obj.value.Find("S")->GetUInt(&S) || S > hint.size())
    return fail("bad hint stream");
  auto adjusted = [&](uint64_t offset) { return offset >= H0 ? offset + H1 : offset; };

  // Page offset hint table.
  BitReader br(hint);
  uint64_t item[14] = {};
  const int widths[14] = { 0, 32, 32, 16, 32, 16, 32, 16, 32, 16, 16, 16, 16, 16 };
  for (int i = 1; i <= 13; i++)
    if (!br.Read(widths[i], &item[i]))
      return fail("truncated page offset hint table");
  std::vector<uint64_t> nobjects(N), length(N), nshared(N);
  for (uint64_t k = 0; k < N; k++)
    if (!br.Read(static_cast<int>(item[3]), &nobjects[k]))
      return fail("truncated page offset hint table");
  br.Align();
  for (uint64_t k = 0; k < N; k++)
    if (!br.Read(static_cast<int>(item[5]), &length[k]))
      return fail("truncated page offset hint table");
  br.Align();
  for (uint64_t k = 0; k < N; k++)
    if (!br.Read(static_cast<int>(item[10]), &nshared[k]))
      return fail("truncated page offset hint table");
  br.Align();
  std::vector<std::vector<uint64_t>> shared_ids(N);
  for (uint64_t k = 0; k < N; k++) {
    if (nshared[k] > r.InUseCount())
      return fail("bad page offset hint table");
    shared_ids[k].resize(nshared[k]);
    for (auto& id : shared_ids[k])
      if (!br.Read(static_cast<int>(item[11]), &id))
        return fail("truncated page offset hint table");
  }
  if (nshared[0] != 0)
    return fail("first page has shared object entries");
  uint64_t page_offset = adjusted(item[2]);
  for (uint64_t k = 0; k < N; k++) {
    uint64_t off = 0, len = 0;
    if (!run(pages[k], nobjects[k] + item[1], &off, &len) || off != page_offset || len != length[k] + item[4])
      return fail("page " + std::to_string(k) + " doesn't match its hint table entry");
    page_offset = off + len;
    if (k == 0 && E != page_offset)
      return fail("/E is not the end of the first page");
  }

  // Shared object hint table: part 6 objects from the first page object, then part 8 objects.
  BitReader bs(hint, S);
  uint64_t so[8] = {};
  const int so_widths[8] = { 0, 32, 32, 32, 32, 16, 32, 16 };
  for (int i = 1; i <= 7; i++)
    if (!bs.Read(so_widths[i], &so[i]))
      return fail("truncated shared object hint table");
  if (so[3] != nobjects[0] + item[1] || so[4] < so[3] || so[4] > r.InUseCount() || so[5] != 0)
    return fail("bad shared object hint table");
  for (const auto& ids : shared_ids)
    for (uint64_t id : ids)
      if (id >= so[4])
        return fail("shared object identifier out of range");
  uint64_t expect_offset = 0;
  for (uint64_t i = 0; i < so[4]; i++) {
    uint64_t delta = 0, off = 0, len = 0;
    if (!bs.Read(static_cast<int>(so[7]), &delta))
      return fail("truncated shared object hint table");
    const uint64_t obj = i < so[3] ? pages[0] + i : so[1] + (i - so[3]);
    if (!span(obj, &off, &len) || len != so[6] + delta || (i == so[3] && off != adjusted(so[2])) ||
        (i != 0 && i != so[3] && off != expect_offset))
      return fail("shared object " + std::to_string(i) + " doesn't match its hint table entry");
    expect_offset = off + len;
  }

  // Outline hint table.
  if (const Object* o = hint_obj.value.Find("O")) {
    uint64_t first = 0, first_offset = 0, count = 0, group = 0, off = 0, len = 0;
    if (!o->GetUInt(&outline_pos) || outline_pos > hint.size())
      return fail("bad outline hint table");
    BitReader bo(hint, outline_pos);
    if (!bo.Read(32, &first) || !bo.Read(32, &first_offset) || !bo.Read(32, &count) || !bo.Read(32, &group) ||
        !run(first, count, &off, &len) || off != adjusted(first_offset) || len != group)
      return fail("outline hint table doesn't match the outlines");
  }

  // /T: the whitespace before the main cross-reference section's entry for object 0.
  if (T >= data.size() || !IsWhitespace(d[T]))
    return fail("bad /T");
  if (data.compare(T + 1, 20, "0000000000 65535 f \n") != 0) {
    Lexer tx(d, data.size(), T + 1);
    uint64_t xref_num = 0, xref_gen = 0;
    LoadedObject xref;
    if (!tx.ReadUInt(&xref_num) || !tx.ReadUInt(&xref_gen) || xref_num > UINT32_MAX ||
        !r.Load(static_cast<uint32_t>(xref_num), 0, &xref, &found) || !found || !xref.value.Find("Type") ||
        !xref.value.Find("Type")->IsName("XRef") || xref.value.Find("Index"))
      return fail("bad /T");
  }
  return true;
}

}  // namespace pdf
