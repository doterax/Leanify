#ifndef FORMATS_PDF_READER_H_
#define FORMATS_PDF_READER_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "pdf_object.h"

namespace pdf {

// An object loaded from the file. For a stream, |value| is its dictionary with /Length made direct, and the raw
// (still encoded) data is data[0, size), pointing into the file buffer or into |owned|.
struct LoadedObject {
  Object value;
  bool is_stream = false;
  const uint8_t* data = nullptr;
  size_t size = 0;
  // For an object stored at an offset (not in an object stream): where the next object may start, just past
  // "endobj" and the whitespace after it.
  size_t end = 0;
};

// Reads the structure of a PDF: header, cross-reference sections (classic tables, xref streams, hybrid files, /Prev
// chains with the newest entry winning) and object streams. It never repairs: an offset that doesn't point at the
// object it should, a /Length that doesn't end at "endstream", anything it can't parse makes Open or Load fail, with
// the reason in error().
class Reader {
 public:
  Reader(const uint8_t* data, size_t size) : data_(data), size_(size) {}

  // Fails for encrypted files too: their strings and streams can't be rewritten without the key.
  bool Open();

  // The header version, e.g. "1.7".
  const std::string& version() const { return version_; }
  // The newest trailer, without the keys that only describe the cross-reference data (/Size, /Prev, /XRefStm and,
  // when it came from an xref stream, the stream's own keys).
  const Object& trailer() const { return trailer_; }
  bool linearized() const { return linearized_; }
  // Object numbers with an in-use entry.
  size_t InUseCount() const;
  // Where object |num| is: at byte |*offset| (*stream = 0), or inside object stream |*stream|. False if free or
  // missing.
  bool Location(uint32_t num, uint64_t* offset, uint32_t* stream) const;

  // Loads object |num| with generation |gen|. *found is false (and the call succeeds) when the reference is to a free
  // or missing object, which reads as null.
  bool Load(uint32_t num, uint16_t gen, LoadedObject* out, bool* found);

  const std::string& error() const { return error_; }

 private:
  struct XrefEntry {
    enum Kind { kFree, kOffset, kCompressed } kind = kFree;
    uint64_t offset = 0;  // kOffset: byte offset. kCompressed: number of the object stream.
    uint32_t gen = 0;     // kOffset: generation. kCompressed: index inside the object stream.
  };
  using XrefSection = std::map<uint32_t, XrefEntry>;

  struct ObjectStream {
    std::vector<std::pair<uint32_t, Object>> objects;
  };

  bool Fail(const std::string& reason);
  bool ReadClassicSection(size_t offset, XrefSection* section, Object* trailer);
  bool ReadXrefStream(size_t offset, XrefSection* section, Object* dict);
  // Parses "num gen obj <object> [stream ... endstream] endobj" at |offset|. A stream's /Length must be direct
  // unless |resolve_length|.
  bool ParseIndirect(size_t offset, uint32_t num, uint16_t gen, bool resolve_length, LoadedObject* out);
  bool LoadObjectStream(uint32_t num, const ObjectStream** out);

  const uint8_t* data_;
  size_t size_;
  std::string version_;
  Object trailer_;
  bool linearized_ = false;
  XrefSection xref_;
  std::map<uint32_t, ObjectStream> object_streams_;
  int load_depth_ = 0;
  std::string error_;
};

// Decodes stream data for the structural streams the reader and the verifier need: no filter, or /FlateDecode with
// PNG (10-15) or TIFF (2, 8 bits) predictors. Anything else fails.
bool DecodeStream(const Object& dict, const uint8_t* data, size_t size, std::vector<uint8_t>* out);

// Undoes the predictor described by a Flate/LZW /DecodeParms dictionary (or null): PNG predictors 10-15 and TIFF
// predictor 2 with 8 bits per component. False if the data doesn't consist of whole rows or the parameters aren't
// supported.
bool Unpredict(const Object& parms, std::vector<uint8_t>* data);

// Decodes an /ASCIIHexDecode or /ASCII85Decode layer (|filter| without the '/'). Strict: the end-of-data marker must
// be present and only whitespace may follow it, so every reader sees the same bytes. False for other filters.
bool DecodeAscii(const std::string& filter, const uint8_t* data, size_t size, std::vector<uint8_t>* out);

// Decodes /LZWDecode data (ISO 32000-1 section 7.4.4; |early_change| is the /EarlyChange parameter). Strict: the
// data must end with the end-of-data code (what follows it, readers ignore); a code outside the table, or more than
// |max_out| bytes of output, fails.
bool DecodeLzw(const uint8_t* data, size_t size, bool early_change, size_t max_out, std::vector<uint8_t>* out);

// The filter list of a stream dictionary (/Filter as a name or an array of names) and the matching /DecodeParms
// list, padded with nulls. False if they aren't direct names / dicts / nulls.
bool GetFilters(const Object& dict, std::vector<std::string>* filters, std::vector<Object>* parms);

}  // namespace pdf

#endif  // FORMATS_PDF_READER_H_
