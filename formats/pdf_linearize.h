#ifndef FORMATS_PDF_LINEARIZE_H_
#define FORMATS_PDF_LINEARIZE_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "pdf_object.h"
#include "pdf_writer.h"

// Linearized ("fast web view") output, ISO 32000-1 Annex F. Where Annex F and Acrobat disagree, or Annex F is
// unclear, this follows qpdf (its manual and `qpdf --check-linearization`), the reference implementation in practice:
// only a primary hint stream, with page offset, shared object and outline hint tables; content stream offsets 0 and
// content lengths equal to page lengths; one object per shared object group.
namespace pdf {

using ObjectKey = std::pair<uint32_t, uint16_t>;

struct LinearizeOptions {
  // Put non-stream objects into object streams, grouped by page, and write xref streams (PDF 1.5). Needs |compress|.
  bool object_streams = false;
  size_t objects_per_stream = 400;
  // Compresses object streams, xref streams and the hint stream. Null: the hint stream is written uncompressed.
  ZlibCompressor compress = nullptr;
};

// Writes |objects| (all objects of the document, under their current numbers; streams with a direct /Length) and
// |trailer| (without /Size and /Prev) as a linearized file. Objects are renumbered in file order and get generation
// 0: |renumber| receives every old key -> new key, |added| the number of objects the writer created (linearization
// dictionary, hint stream, object streams, xref streams).
//
// False, with |reason|, when the document can't be linearized as it is: pages that inherit attributes from the page
// tree (Annex F needs them on the page; moving them would change objects), a malformed page tree, a direct /Outlines,
// references to objects that don't exist, or values that don't fit the 32-bit hint table fields.
bool WriteLinearized(const std::string& version, const std::vector<OutObject>& objects, const Object& trailer,
                     const LinearizeOptions& options, std::string* out, std::map<ObjectKey, ObjectKey>* renumber,
                     size_t* added, std::string* reason);

// Reads a file written by WriteLinearized back and checks its linearization data against the file itself: the
// parameter dictionary (/L, /H, /O, /E, /N, /T) and every entry of the page offset, shared object and outline hint
// tables against the actual object positions and lengths.
bool CheckLinearization(const std::string& data, std::string* reason);

}  // namespace pdf

#endif  // FORMATS_PDF_LINEARIZE_H_
