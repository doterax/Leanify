#include "jpeg.h"

#include <algorithm>
#include <csetjmp>  // for mozjpeg error handling
#include <cstring>

#include <mozjpeg/jpeglib.h>

#include "../leanify.h"
#include "../log.h"
#include "../bytes.h"
#include "../utils.h"
#include "../options.h"

const uint8_t Jpeg::header_magic[] = { 0xFF, 0xD8, 0xFF };

namespace {

// One jump buffer per thread: with -p several JPEGs are decoded concurrently and a
// shared buffer would make one thread longjmp into another thread's stack.
thread_local jmp_buf setjmp_buffer;

bool StartsWith(const jpeg_saved_marker_ptr marker, const char* prefix, size_t prefix_size) {
  return marker->data_length >= prefix_size && memcmp(marker->data, prefix, prefix_size) == 0;
}

// An APP1 segment holding XMP: the main packet or a part of extended XMP.
bool IsXmpSegment(const jpeg_saved_marker_ptr marker) {
  static const char kXmp[] = "http://ns.adobe.com/xap/1.0/";              // followed by NUL
  static const char kExtendedXmp[] = "http://ns.adobe.com/xmp/extension/";  // followed by NUL
  return StartsWith(marker, kXmp, sizeof(kXmp)) || StartsWith(marker, kExtendedXmp, sizeof(kExtendedXmp));
}

// Charges the DCT coefficients of the image whose header |info| has read to the decompression budget. mozjpeg keeps
// them all in memory (no backing store), sized by the dimensions in the header alone: a 1 KB file can declare a
// 65535 x 65535 image and ask for gigabytes. Too large for the budget: the image is left as it is.
bool ReserveCoefficientMemory(const jpeg_decompress_struct& info) {
  uint64_t bytes = 0;
  for (int i = 0; i < info.num_components; i++)
    bytes += static_cast<uint64_t>(info.comp_info[i].width_in_blocks) * info.comp_info[i].height_in_blocks *
             sizeof(JBLOCK);
  return ReserveDecompressBudget(bytes);
}

void mozjpeg_error_handler(j_common_ptr cinfo) {
  (*cinfo->err->output_message)(cinfo);

  if (cinfo->client_data != nullptr)
    jpeg_destroy(static_cast<j_common_ptr>(cinfo->client_data));

  longjmp(setjmp_buffer, 1);
}

// Warnings while decoding (corrupt or truncated data, extraneous bytes, ...) mean the decoder had to guess: missing
// data is filled with zeros, which re-encoding would write out as if it were part of the image, and other decoders may
// show something else. Such a file is left as it is. Stopping at the first warning also keeps a tiny truncated file
// that declares a huge image from costing seconds of decoding.
void mozjpeg_warning_handler(j_common_ptr cinfo, int msg_level) {
  if (msg_level >= 0)
    return;  // trace messages
  char message[JMSG_LENGTH_MAX];
  (*cinfo->err->format_message)(cinfo, message);
  VerbosePrint("JPEG data is damaged (", message, "), skip.");
  longjmp(setjmp_buffer, 1);
}

void CompressJpeg(const j_decompress_ptr srcinfo, jvirt_barray_ptr* coef_arrays, bool baseline, bool arithmetic,
                  bool keep_exif, bool keep_app2, uint8_t** outbuffer, unsigned long* outsize) {
  jpeg_compress_struct dstinfo;
  dstinfo.client_data = &dstinfo;

  jpeg_error_mgr jdsterr;
  dstinfo.err = jpeg_std_error(&jdsterr);
  jdsterr.error_exit = mozjpeg_error_handler;

  jpeg_create_compress(&dstinfo);

  if (GetOptions().verbose) {
    dstinfo.err->trace_level++;
  }
  if (baseline) {
    jpeg_c_set_int_param(&dstinfo, JINT_COMPRESS_PROFILE, JCP_FASTEST);
  }

  /* Initialize destination compression parameters from source values */
  jpeg_copy_critical_parameters(srcinfo, &dstinfo);

  // use arithmetic coding if input file is arithmetic coded or if forced to
  if (arithmetic) {
    dstinfo.arith_code = true;
    dstinfo.optimize_coding = false;
  } else {
    dstinfo.optimize_coding = true;
  }

  /* Specify data destination for compression */
  jpeg_mem_dest(&dstinfo, outbuffer, outsize);

  /* Start compressor (note no image data is actually written here) */
  jpeg_write_coefficients(&dstinfo, coef_arrays);

  for (auto marker = srcinfo->marker_list; marker; marker = marker->next) {
    // APP1 is always read (Exif orientation warning): Exif and XMP segments are written back when kept.
    if (marker->marker == JPEG_APP0 + 1 && !keep_exif && !(GetOptions().keep_xmp && IsXmpSegment(marker)))
      continue;
    // APP2 is always read (to detect MPF) but only written back when ICC profiles / all metadata are kept.
    if (marker->marker == JPEG_APP0 + 2 && !keep_app2)
      continue;
    jpeg_write_marker(&dstinfo, marker->marker, marker->data, marker->data_length);
  }

  /* Finish compression and release memory */
  jpeg_finish_compress(&dstinfo);
  jpeg_destroy_compress(&dstinfo);
}

}  // namespace

size_t Jpeg::Leanify(size_t size_leanified /*= 0*/) {
  jpeg_decompress_struct srcinfo;
  srcinfo.client_data = nullptr;

  jpeg_error_mgr jsrcerr;
  srcinfo.err = jpeg_std_error(&jsrcerr);
  jsrcerr.error_exit = mozjpeg_error_handler;
  jsrcerr.emit_message = mozjpeg_warning_handler;

  if (setjmp(setjmp_buffer)) {
    jpeg_destroy_decompress(&srcinfo);

    return Format::Leanify(size_leanified);
  }

  jpeg_create_decompress(&srcinfo);

  /* Specify data source for decompression */
  jpeg_mem_src(&srcinfo, fp_, size_);

  // Always save exif to show warning if orientation might change.
  jpeg_save_markers(&srcinfo, JPEG_APP0 + 1, 0xFFFF);
  // Always save APP2: it holds both ICC profiles and the MPF index checked below.
  jpeg_save_markers(&srcinfo, JPEG_APP0 + 2, 0xFFFF);
  if (GetOptions().jpeg.keep_all_metadata) {
    // Save the rest APPn markers.
    for (int i = 3; i < 16; i++)
      jpeg_save_markers(&srcinfo, JPEG_APP0 + i, 0xFFFF);
    // Save comments.
    jpeg_save_markers(&srcinfo, JPEG_COM, 0xFFFF);
  } else if (GetOptions().jpeg.keep_iptc) {
    // IPTC lives in APP13 ("Photoshop 3.0"); every saved marker that CompressJpeg does not filter is written back.
    jpeg_save_markers(&srcinfo, JPEG_APP0 + 13, 0xFFFF);
  }

  jpeg_read_header(&srcinfo, true);

  // MPF (multi-picture format: MPO stereo images, Ultra HDR gain maps, ...) stores further images after the first
  // EOI and locates them by offsets relative to this marker. Re-encoding the first image would invalidate those
  // offsets and dropping the data after EOI would lose the images, so leave such files alone.
  for (auto marker = srcinfo.marker_list; marker; marker = marker->next) {
    if (marker->marker == JPEG_APP0 + 2 && marker->data_length >= 4 && memcmp(marker->data, "MPF\0", 4) == 0) {
      VerbosePrint("JPEG contains MPF data, skip.");
      jpeg_destroy_decompress(&srcinfo);
      return Format::Leanify(size_leanified);
    }
  }

  if (!GetOptions().jpeg.keep_exif && !GetOptions().jpeg.keep_all_metadata) {
    for (auto marker = srcinfo.marker_list; marker; marker = marker->next) {
      if (marker->marker == JPEG_APP0 + 1) {
        // Tag number: 0x0112, data format: unsigned short(3), number of components: 1
        const uint8_t kExifOrientation[] = { 0x12, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00 };
        const uint8_t kExifOrientationMotorola[] = { 0x01, 0x12, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01 };
        uint8_t* start = marker->data;
        // The 2-byte value follows the 8-byte pattern, so a match must end at least 2 bytes before the marker does.
        if (marker->data_length < sizeof(kExifOrientation) + 2)
          break;
        uint8_t* end = start + marker->data_length - 2;
        uint8_t* orientation_tag = std::search(start, end, kExifOrientation, std::end(kExifOrientation));
        bool big_endian = false;
        if (orientation_tag == end) {
          orientation_tag = std::search(start, end, kExifOrientationMotorola, std::end(kExifOrientationMotorola));
          big_endian = orientation_tag != end;
        }
        if (orientation_tag != end) {
          const uint8_t* value = orientation_tag + sizeof(kExifOrientation);
          uint16_t orientation = big_endian ? ReadBE16(value) : ReadLE16(value);
          // Only show warning if it's not the default upper left.
          if (orientation != 1) {
            LogInfo("Warning: The Exif being removed contains orientation data, result image might have wrong "
                    "orientation, use --keep-exif to keep Exif.");
          }
        }
        break;
      }
    }
  }

  if (!ReserveCoefficientMemory(srcinfo)) {
    VerbosePrint("JPEG image too large for the memory limit, skip.");
    jpeg_destroy_decompress(&srcinfo);
    return Format::Leanify(size_leanified);
  }

  /* Read source file as DCT coefficients */
  auto coef_arrays = jpeg_read_coefficients(&srcinfo);

  // Raw malloc'ed buffers on purpose: mozjpeg reports errors by longjmp back to the setjmp above, and a longjmp that
  // skips the destructor of an object like unique_ptr is undefined behaviour. A corrupt file can at worst leak them.
  uint8_t* outbuffer = nullptr;
  unsigned long outsize = 0;

  // Try progressive unless fast mode.
  if (!GetOptions().fast) {
    CompressJpeg(&srcinfo, coef_arrays, false, srcinfo.arith_code || GetOptions().jpeg.force_arithmetic_coding,
                 GetOptions().jpeg.keep_all_metadata || GetOptions().jpeg.keep_exif, GetOptions().jpeg.keep_all_metadata || GetOptions().keep_icc_profile, &outbuffer, &outsize);
  }

  // Try baseline if fast mode or small file.
  if (GetOptions().fast || size_ < 32768) {
    uint8_t* baseline_buffer = nullptr;
    unsigned long baseline_size = 0;

    CompressJpeg(&srcinfo, coef_arrays, true, srcinfo.arith_code || GetOptions().jpeg.force_arithmetic_coding,
                 GetOptions().jpeg.keep_all_metadata || GetOptions().jpeg.keep_exif, GetOptions().jpeg.keep_all_metadata || GetOptions().keep_icc_profile, &baseline_buffer,
                 &baseline_size);
    // In fast mode there is no progressive result yet (outbuffer is null, outsize 0).
    if (!outbuffer || baseline_size < outsize) {
      free(outbuffer);
      outbuffer = baseline_buffer;
      outsize = baseline_size;
    } else {
      free(baseline_buffer);
    }
  }

  (void)jpeg_finish_decompress(&srcinfo);

  // Data after EOI (e.g. the video of a motion photo) is not part of the image and would be dropped by re-encoding.
  // Zero or 0xFF padding is harmless; anything else means the original must be kept.
  bool has_trailing_data = false;
  {
    const uint8_t* rest = srcinfo.src->next_input_byte;
    size_t rest_len = srcinfo.src->bytes_in_buffer;
    has_trailing_data =
        std::any_of(rest, rest + rest_len, [](uint8_t c) { return c != 0x00 && c != 0xFF; });
  }
  jpeg_destroy_decompress(&srcinfo);
  if (has_trailing_data) {
    VerbosePrint("JPEG has data after EOI, skip.");
    free(outbuffer);
    outbuffer = nullptr;
    outsize = size_;  // forces the original to be kept below
  }

  fp_ -= size_leanified;
  // use mozjpeg result if it's smaller than original
  if (outbuffer && outsize > 0 && outsize < size_) {
    memcpy(fp_, outbuffer, outsize);
    size_ = outsize;
  } else {
    memmove(fp_, fp_ + size_leanified, size_);
  }
  free(outbuffer);

  return size_;
}
