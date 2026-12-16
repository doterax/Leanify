#ifndef FORMATS_PDF_WRITER_H_
#define FORMATS_PDF_WRITER_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "pdf_object.h"

namespace pdf {

// One object of the output file. A stream's dictionary must already carry the right direct /Length.
struct OutObject {
  uint32_t num = 0;
  uint16_t gen = 0;
  Object value;
  bool is_stream = false;
  const uint8_t* data = nullptr;
  size_t size = 0;
};

// The layout step: the order in which objects are written (indices into |objects|). Kept apart from serialization so
// a linearized layout can be added without touching the writer.
std::vector<size_t> LayoutByNumber(const std::vector<OutObject>& objects);

// Serializes a complete, single-revision PDF: header with |version| and a binary comment line, the objects in
// |layout| order, a classic xref table and |trailer| (with a fresh /Size). Separators follow the conservative forms
// of PDF/A (EOL around obj/endobj, EOL before endstream), which every reader accepts.
std::string Write(const std::string& version, const std::vector<OutObject>& objects, const std::vector<size_t>& layout,
                  const Object& trailer);

// Compresses data into a zlib stream (zopfli in Leanify, anything zlib-compatible in tests).
using ZlibCompressor = std::vector<uint8_t> (*)(const uint8_t* data, size_t size);

struct CompactOptions {
  // First object number free for the object streams and the xref stream: above every number the objects use or
  // reference, so that no reference (not even one to a missing object) can resolve to them.
  uint32_t first_new_num = 1;
  // Non-stream objects per object stream. Measured on the private corpus: 100 -> 400 saves ~0.1%, unlimited only
  // ~0.02% more; 400 bounds what a reader inflates to fetch one object.
  size_t objects_per_stream = 400;
  ZlibCompressor compress = nullptr;
};

// Like Write, but non-stream objects with generation 0 go into object streams (/Type /ObjStm) and the
// cross-reference data is an xref stream (PDF 1.5). Returns the number of objects it added (object streams and the
// xref stream) in |added|.
std::string WriteCompact(const std::string& version, const std::vector<OutObject>& objects,
                         const std::vector<size_t>& layout, const Object& trailer, const CompactOptions& options,
                         size_t* added);

}  // namespace pdf

#endif  // FORMATS_PDF_WRITER_H_
