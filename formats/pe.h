#ifndef FORMATS_PE_H_
#define FORMATS_PE_H_

#include <cstdint>
#include <string>
#include <vector>

#include "../utils.h"
#include "format.h"
#include "../options.h"

// PE format specification
// http://msdn.microsoft.com/en-us/gg463119.aspx


class Pe : public Format {
 public:
  using Format::Format;

  size_t Leanify(size_t size_leanified = 0) override;

  static const uint8_t header_magic[2];

 private:
  // modified from winnt.h

  PACK(struct ImageFileHeader {
    uint16_t Machine;
    uint16_t NumberOfSections;
    uint32_t TimeDateStamp;
    uint32_t PointerToSymbolTable;
    uint32_t NumberOfSymbols;
    uint16_t SizeOfOptionalHeader;
    uint16_t Characteristics;
  });

  PACK(struct ImageOptionalHeader {
    uint16_t Magic;
    uint8_t MajorLinkerVersion;
    uint8_t MinorLinkerVersion;
    uint32_t SizeOfCode;
    uint32_t SizeOfInitializedData;
    uint32_t SizeOfUninitializedData;
    uint32_t AddressOfEntryPoint;
    uint32_t BaseOfCode;
    uint32_t BaseOfData;  // PE32+ does not have BaseOfData
    uint32_t ImageBase;   // PE32+ has uint64_t ImageBase
    uint32_t SectionAlignment;
    uint32_t FileAlignment;
    uint16_t MajorOperatingSystemVersion;
    uint16_t MinorOperatingSystemVersion;
    uint16_t MajorImageVersion;
    uint16_t MinorImageVersion;
    uint16_t MajorSubsystemVersion;
    uint16_t MinorSubsystemVersion;
    uint32_t Win32VersionValue;
    uint32_t SizeOfImage;
    uint32_t SizeOfHeaders;
    uint32_t CheckSum;
    uint16_t Subsystem;
    uint16_t DllCharacteristics;
    uint32_t SizeOfStackReserve;  // do not use anything below if it is PE32+
    uint32_t SizeOfStackCommit;
    uint32_t SizeOfHeapReserve;
    uint32_t SizeOfHeapCommit;
    uint32_t LoaderFlags;
    uint32_t NumberOfRvaAndSizes;
  });

  PACK(struct ImageDataDirectory {
    uint32_t VirtualAddress;
    uint32_t Size;
  });

  PACK(struct ImageSectionHeader {
    uint8_t Name[8];
    union {
      uint32_t PhysicalAddress;
      uint32_t VirtualSize;
    };
    uint32_t VirtualAddress;
    uint32_t SizeOfRawData;
    uint32_t PointerToRawData;
    uint32_t PointerToRelocations;
    uint32_t PointerToLinenumbers;
    uint16_t NumberOfRelocations;
    uint16_t NumberOfLinenumbers;
    uint32_t Characteristics;
  });

  PACK(struct ImageResourceDirectory {
    uint32_t Characteristics;
    uint32_t TimeDateStamp;
    uint16_t MajorVersion;
    uint16_t MinorVersion;
    uint16_t NumberOfNamedEntries;
    uint16_t NumberOfIdEntries;
  });

  PACK(struct ImageResourceDirectoryEntry {
    union {
      struct {
        uint32_t NameOffset : 31;
        uint32_t NameIsString : 1;
      };
      uint32_t Name;
      uint16_t Id;
    };
    union {
      uint32_t OffsetToData;
      struct {
        uint32_t OffsetToDirectory : 31;
        uint32_t DataIsDirectory : 1;
      };
    };
  });

  PACK(struct ImageResourceDataEntry {
    uint32_t OffsetToData;
    uint32_t Size;
    uint32_t CodePage;
    uint32_t Reserved;
  });

  struct RsrcEntry {
    ImageResourceDataEntry* entry = nullptr;
    ImageResourceDirectoryEntry* dir_entry = nullptr;
    std::string name;
  };

  // Where the headers, the relocation section and the resource section are, before and after the rewrite. The
  // header pointers point into the output once the headers have been moved.
  struct Layout {
    ImageFileHeader* image_file_header = nullptr;
    ImageOptionalHeader* optional_header = nullptr;
    ImageDataDirectory* data_directories = nullptr;
    ImageSectionHeader* section_table = nullptr;
    uint32_t header_size_aligned = 0;
    size_t header_size_leanified = 0;
    uint32_t reloc_virtual_address = 0;
    uint32_t reloc_raw_offset = 0;
    uint32_t reloc_raw_size = 0;
    uint32_t reloc_virtual_size = 0;
    uint32_t rsrc_virtual_address = 0;
    uint32_t rsrc_raw_offset = 0;
    uint32_t rsrc_virtual_size = 0;
    size_t rsrc_size_leanified = 0;
    // bytes removed from the file so far
    size_t pe_size_leanified = 0;
  };

  void LeanifyResources(Layout& l, size_t size_leanified, uint32_t reloc_end);
  void UpdateSectionTableAndDirectories(const Layout& l, int rsrc_decrease_size);

  // Read-only checks run before anything is modified: rejects malformed headers, sections or resource trees that the
  // in-place rewrite below would read or write out of bounds, and files whose layout it cannot preserve (Authenticode
  // signature, data appended after the last section).
  bool IsSafeToModify(const ImageFileHeader* image_file_header, const ImageOptionalHeader* optional_header) const;
  // Offset of the first section's raw data (the end of the header area), at most SizeOfHeaders and the file size.
  uint32_t FirstSectionOffset(const ImageFileHeader* image_file_header,
                              const ImageOptionalHeader* optional_header) const;
  // Whether anything besides the headers (which end at |headers_end|) lives in the header area, or the file is packed
  // by UPX, so that the headers must stay where they are. Read-only.
  bool HeaderAreaHoldsOtherData(const ImageFileHeader* image_file_header, const ImageOptionalHeader* optional_header,
                                size_t headers_end) const;
  bool IsResourceDirectoryValid(const uint8_t* rsrc, uint32_t rsrc_size, uint32_t dir_offset, int depth) const;

  // decrease RVA inside rsrc section
  void TraverseRSRC(ImageResourceDirectory* res_dir, std::string name = "", const uint32_t move_size = 0);
  bool IsRSRCValid(uint32_t rsrc_virtual_address, uint32_t rsrc_virtual_size);

  uint8_t* rsrc_ = nullptr;
  uint32_t rsrc_raw_size_ = 0;

  std::vector<RsrcEntry> rsrc_data_;
};

#endif  // FORMATS_PE_H_
