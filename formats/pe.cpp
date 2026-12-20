#include "pe.h"

#include <algorithm>
#include <cstring>
#include <utility>

#include "../log.h"
#include "../bytes.h"
#include "../leanify.h"
#include "../utils.h"
#include "../options.h"

using std::string;

const uint8_t Pe::header_magic[] = { 'M', 'Z' };

namespace {

const string resource_types[] = {
  // 0 - 9
  "", "CURSOR", "BITMAP", "ICON", "MENU", "DIALOG", "STRING", "FONTDIR", "FONT", "ACCELERATOR",
  // 10 - 19
  "RCDATA", "MESSAGETABLE", "GROUP_CURSOR", "", "GROUP_ICON", "", "VERSION", "DLGINCLUDE", "", "PLUGPLAY",
  // 20 - 24
  "VXD", "ANICURSOR", "ANIICON", "HTML", "MANIFEST"
};

}  // namespace

size_t Pe::Leanify(size_t size_leanified /*= 0*/) {
  Layout l;
  // e_lfanew lives at 0x3C in the DOS header
  if (size_ < 0x40) {
    LogError("Not a valid PE file.");
    return Format::Leanify(size_leanified);
  }

  // Checked before any sum with it: in 32-bit arithmetic, e_lfanew = 0xFFFFFFFF plus the header sizes wraps around
  // to a small number.
  const uint32_t pe_header_offset = ReadLE32(fp_ + 0x3C);
  if (pe_header_offset > size_ ||
      size_ - pe_header_offset < 4 + sizeof(ImageFileHeader) + sizeof(ImageOptionalHeader)) {
    LogError("Not a valid PE file.");
    return Format::Leanify(size_leanified);
  }
  l.image_file_header = reinterpret_cast<ImageFileHeader*>(fp_ + pe_header_offset + 4);
  l.optional_header =
      reinterpret_cast<ImageOptionalHeader*>((char*)l.image_file_header + sizeof(ImageFileHeader));
  size_t total_header_size = static_cast<size_t>(pe_header_offset) + 4 + sizeof(ImageFileHeader);
  size_t min_header_size = total_header_size + sizeof(ImageOptionalHeader);

  // check PE signature: PE00
  // check Section Table is not out of file range
  if (ReadLE32(fp_ + pe_header_offset) != 0x00004550 ||
      (total_header_size += l.image_file_header->SizeOfOptionalHeader +
                            sizeof(ImageSectionHeader) * l.image_file_header->NumberOfSections) > size_ ||
      (l.optional_header->Magic != 0x10B && l.optional_header->Magic != 0x20B) || l.optional_header->FileAlignment == 0 ||
      l.optional_header->SectionAlignment == 0) {
    LogError("Not a valid PE file.");
    return Format::Leanify(size_leanified);
  }

  if (l.optional_header->Subsystem == 1) {
    VerbosePrint(".sys (driver file) detected, skip.");
    return Format::Leanify(size_leanified);
  }

  // Everything below rewrites the file in place, so every structure it touches is validated first.
  if (!IsSafeToModify(l.image_file_header, l.optional_header)) {
    return Format::Leanify(size_leanified);
  }

  // make sure total_header_size will cover Optional Header
  if (total_header_size < min_header_size)
    total_header_size = min_header_size;

  // Moving the PE header and zeroing the rest of the header area is only safe when that area holds nothing else.
  // Packers keep data there (UPX: its "UPX!" block, needed to unpack), old linkers the bound import table, and UPX's
  // unpacking stub patches section flags in the in-memory headers at an offset fixed when the file was packed: with
  // the header moved, the flags stay writable and the MSVC runtime fails with R6002.
  const bool keep_headers = HeaderAreaHoldsOtherData(l.image_file_header, l.optional_header, total_header_size);
  const size_t header_end = total_header_size;

  const uint32_t new_pe_header_offset = 0x10;

  if (keep_headers) {
    VerbosePrint("PE header area holds other data (e.g. a packer), headers kept in place.");
    if (size_leanified) {
      memmove(fp_ - size_leanified, fp_, FirstSectionOffset(l.image_file_header, l.optional_header));
      l.image_file_header = reinterpret_cast<ImageFileHeader*>(fp_ - size_leanified + pe_header_offset + 4);
      l.optional_header =
          reinterpret_cast<ImageOptionalHeader*>((char*)l.image_file_header + sizeof(ImageFileHeader));
    }
  } else if (pe_header_offset >= 0x40) {
    // if original file's PE header is not overlapped with DOS header
    // then we can overlap it to save some space
    total_header_size -= pe_header_offset - new_pe_header_offset;
    memcpy(fp_ - size_leanified, header_magic, sizeof(header_magic));
    memset(fp_ - size_leanified + sizeof(header_magic), 0, new_pe_header_offset - sizeof(header_magic));
    memmove(fp_ - size_leanified + new_pe_header_offset, fp_ + pe_header_offset,
            total_header_size - new_pe_header_offset);
    l.image_file_header = reinterpret_cast<ImageFileHeader*>(fp_ - size_leanified + 0x14);
    l.optional_header = reinterpret_cast<ImageOptionalHeader*>((char*)l.image_file_header + sizeof(ImageFileHeader));
    // set new PE Header offset
    WriteLE32(fp_ - size_leanified + 0x3C, new_pe_header_offset);
  } else {
    // this file probably already packed with some extreme packer
    VerbosePrint("PE Header already overlaps DOS Header.");
    if (size_leanified) {
      // move entire SizeOfHeaders to make sure nothing was missed
      memmove(fp_ - size_leanified, fp_, ReadLE32(fp_ + pe_header_offset + 0x54));
      l.image_file_header = reinterpret_cast<ImageFileHeader*>(fp_ - size_leanified + pe_header_offset + 4);
      l.optional_header =
          reinterpret_cast<ImageOptionalHeader*>((char*)l.image_file_header + sizeof(ImageFileHeader));
    }
  }

  // Data Directories
  // PE32:    Magic number: 0x10B     Offset: 0x60
  // PE32+:   Magic number: 0x20B     Offset: 0x70
  l.data_directories =
      reinterpret_cast<ImageDataDirectory*>((char*)l.optional_header + (l.optional_header->Magic == 0x10B ? 0x60 : 0x70));

  // Section Table
  l.section_table =
      reinterpret_cast<ImageSectionHeader*>((char*)l.optional_header + l.image_file_header->SizeOfOptionalHeader);

  // Base Relocation Table VirtualAddress
  l.reloc_virtual_address = l.data_directories[5].VirtualAddress;
  l.rsrc_virtual_address = l.data_directories[2].VirtualAddress;

  l.reloc_raw_offset = 0;
  l.reloc_raw_size = 0;
  l.rsrc_raw_offset = 0;
  l.rsrc_virtual_size = 0;

  // 0x2000: IMAGE_FILE_DLL
  // 0x0040: IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE
  // only remove reloc section if it's not dll and the image does not opt into ASLR: without relocations the loader
  // cannot rebase it, which disables ASLR or, with mandatory ASLR, stops the image from loading at all.
  if (!(l.image_file_header->Characteristics & 0x2000) && !(l.optional_header->DllCharacteristics & 0x0040)) {
    // set IMAGE_FILE_RELOCS_STRIPPED
    l.image_file_header->Characteristics |= 0x0001;
  }

  // Some PE have wrong SizeOfHeaders, e.g. files packed by UPX
  // I have to find the smallest PointerToRawData in all sections
  // If that is smaller than SizeOfHeaders, then that's the correct SizeOfHeaders
  uint32_t correct_size_of_headers = l.optional_header->SizeOfHeaders;

  // looking for reloc and rsrc in Section Table
  for (int i = 0; i < l.image_file_header->NumberOfSections; i++) {
    if (l.reloc_virtual_address && l.section_table[i].VirtualAddress == l.reloc_virtual_address) {
      // if IMAGE_FILE_RELOCS_STRIPPED is set
      if (l.image_file_header->Characteristics & 0x0001) {
        l.reloc_raw_offset = l.section_table[i].PointerToRawData;
        l.reloc_raw_size = l.section_table[i].SizeOfRawData;

        // remove Relocation Table in Data Directories
        l.data_directories[5].VirtualAddress = 0;
        l.data_directories[5].Size = 0;

        l.image_file_header->NumberOfSections--;

        // move sections after reloc forward
        memmove(&l.section_table[i], &l.section_table[i + 1],
                sizeof(ImageSectionHeader) * (l.image_file_header->NumberOfSections - i));

        total_header_size -= sizeof(ImageSectionHeader);
        i--;

        VerbosePrint("Relocation Table removed.");
      }
    } else if (l.rsrc_virtual_address && l.section_table[i].VirtualAddress == l.rsrc_virtual_address) {
      l.rsrc_raw_offset = l.section_table[i].PointerToRawData;
      rsrc_raw_size_ = l.section_table[i].SizeOfRawData;
      l.rsrc_virtual_size = l.section_table[i].VirtualSize;
      rsrc_ = fp_ + l.rsrc_raw_offset;
    }
    if (l.section_table[i].PointerToRawData < correct_size_of_headers && l.section_table[i].SizeOfRawData) {
      correct_size_of_headers = l.section_table[i].PointerToRawData;
    }
  }

  if (correct_size_of_headers > size_)
    correct_size_of_headers = size_;

  // has to be multiple of FileAlignment
  l.header_size_aligned = RoundUp(total_header_size, l.optional_header->FileAlignment);
  l.pe_size_leanified = 0;
  l.header_size_leanified = 0;

  // if header size is reduced after aligned
  if (keep_headers) {
    l.header_size_aligned = correct_size_of_headers;
    // Clear the section header freed by removing the relocation section, if any.
    memset(fp_ - size_leanified + total_header_size, 0, header_end - total_header_size);
  } else if (l.header_size_aligned < correct_size_of_headers) {
    l.header_size_leanified = l.pe_size_leanified = correct_size_of_headers - l.header_size_aligned;
    l.optional_header->SizeOfHeaders = l.header_size_aligned;
  } else if (total_header_size <= correct_size_of_headers) {
    l.header_size_aligned = correct_size_of_headers;
  }

  // fill the rest of the headers with 0
  // only if PE Header offset has changed
  if (!keep_headers && pe_header_offset >= 0x40) {
    memset(fp_ - size_leanified + total_header_size, 0, l.header_size_aligned - total_header_size);
  }

  // multiple of SectionAlignment
  l.reloc_virtual_size = RoundUp(l.reloc_raw_size, l.optional_header->SectionAlignment);

  // set ASLR in DllCharacteristics to false
  // it seems this isn't necessary
  // *(uint16_t *)(l.optional_header + 0x46) &= ~0x0040;

  uint32_t reloc_end = l.reloc_raw_offset + l.reloc_raw_size;
  l.rsrc_size_leanified = 0;
  if (rsrc_raw_size_) {
    // decrease RVA inside rsrc section
    if (l.rsrc_virtual_address > l.reloc_virtual_address) {
      TraverseRSRC(reinterpret_cast<ImageResourceDirectory*>(fp_ + l.rsrc_raw_offset), "", l.reloc_virtual_size);
      l.rsrc_virtual_address -= l.reloc_virtual_size;
    } else {
      // only save all the data addresses to vector
      TraverseRSRC(reinterpret_cast<ImageResourceDirectory*>(fp_ + l.rsrc_raw_offset));
    }

    VerbosePrint(rsrc_data_.size(), " embedded resources found.");
    // sort it according to it's data offset
    std::sort(rsrc_data_.begin(), rsrc_data_.end(),
              [](const RsrcEntry& a, const RsrcEntry& b) { return a.entry->OffsetToData < b.entry->OffsetToData; });

    // detect non standard resource, maybe produced by some packer
    if (rsrc_data_.empty() || !IsRSRCValid(l.rsrc_virtual_address, l.rsrc_virtual_size)) {
      VerbosePrint("Non standard resource detected.");
      if (l.reloc_raw_size) {
        // move everything before reloc
        memmove(fp_ - size_leanified + l.header_size_aligned, fp_ + l.header_size_aligned + l.pe_size_leanified,
                l.reloc_raw_offset - l.header_size_aligned);

        // move everything after reloc
        memmove(fp_ - size_leanified + l.reloc_raw_offset - l.pe_size_leanified, fp_ + reloc_end, size_ - l.reloc_raw_offset);
        l.pe_size_leanified += l.reloc_raw_size;
      } else {
        memmove(fp_ - size_leanified + l.header_size_aligned, fp_ + l.header_size_aligned + l.pe_size_leanified,
                size_ - l.header_size_aligned - l.pe_size_leanified);
      }
    } else {
      LeanifyResources(l, size_leanified, reloc_end);
    }

  } else if (l.reloc_raw_size) {
    // no rsrc but have reloc to remove

    // move everything before reloc
    memmove(fp_ - size_leanified + l.header_size_aligned, fp_ + l.header_size_aligned + l.pe_size_leanified,
            l.reloc_raw_offset - l.header_size_aligned);

    // move everything after reloc
    memmove(fp_ - size_leanified + l.reloc_raw_offset - l.pe_size_leanified, fp_ + reloc_end, size_ - l.reloc_raw_offset);
    l.pe_size_leanified += l.reloc_raw_size;
  } else {
    // no rsrc and no reloc
    memmove(fp_ - size_leanified + l.header_size_aligned, fp_ + l.header_size_aligned + l.pe_size_leanified,
            size_ - l.header_size_aligned - l.pe_size_leanified);
  }

  // decrease SizeOfImage
  int rsrc_decrease_size = RoundUp(l.data_directories[2].Size, l.optional_header->SectionAlignment) -
                           RoundUp(l.rsrc_virtual_size, l.optional_header->SectionAlignment);
  if (rsrc_decrease_size < 0)
    rsrc_decrease_size = 0;

  l.optional_header->SizeOfImage -= l.reloc_virtual_size + rsrc_decrease_size;

  UpdateSectionTableAndDirectories(l, rsrc_decrease_size);

  fp_ -= size_leanified;
  size_ -= l.pe_size_leanified;

  return size_;
}

// Leanifies every resource of a standard resource section, packs them together, and moves the rest of the file
// (sections after the resource section, and the relocation section if it is removed) down accordingly.
void Pe::LeanifyResources(Layout& l, size_t size_leanified, uint32_t reloc_end) {
  // should do this before memmove
  uint32_t old_end = rsrc_data_.back().entry->OffsetToData + rsrc_data_.back().entry->Size;
  uint32_t last_end = rsrc_data_[0].entry->OffsetToData;

  if (l.reloc_raw_size && l.reloc_raw_offset < l.rsrc_raw_offset) {
    // move everything before reloc
    memmove(fp_ - size_leanified + l.header_size_aligned, fp_ + l.header_size_aligned + l.pe_size_leanified,
            l.reloc_raw_offset - l.header_size_aligned - l.pe_size_leanified);

    // move things between reloc and first data of rsrc
    memmove(fp_ - size_leanified + l.reloc_raw_offset - l.pe_size_leanified, fp_ + reloc_end,
            l.rsrc_raw_offset - reloc_end + rsrc_data_[0].entry->OffsetToData - l.rsrc_virtual_address);
    l.pe_size_leanified += l.reloc_raw_size;

  } else {
    // move everything before first data of rsrc
    memmove(fp_ - size_leanified + l.header_size_aligned, fp_ + l.header_size_aligned + l.pe_size_leanified,
            l.rsrc_raw_offset - l.pe_size_leanified - l.header_size_aligned + rsrc_data_[0].entry->OffsetToData -
                l.rsrc_virtual_address);
  }

  for (auto& res : rsrc_data_) {
    if (CanRecurse()) {
      // print resource name
      PrintFileName(res.name, depth_ + 1);
    }

    // The offset of the data entry itself.
    uint32_t entry_offset = reinterpret_cast<uint8_t*>(res.entry) - rsrc_ + l.rsrc_virtual_address;
    // Some PE stores the data entry right before actual data.
    if (entry_offset >= last_end && entry_offset < res.entry->OffsetToData) {
      memmove(fp_ - size_leanified + l.rsrc_raw_offset + last_end - l.rsrc_virtual_address - l.pe_size_leanified,
              fp_ + l.rsrc_raw_offset + entry_offset - l.rsrc_virtual_address, sizeof(ImageResourceDataEntry));
      uint32_t diff = entry_offset - last_end;
      res.entry = reinterpret_cast<ImageResourceDataEntry*>(reinterpret_cast<uint8_t*>(res.entry) - diff);

      res.dir_entry = reinterpret_cast<ImageResourceDirectoryEntry*>(reinterpret_cast<uint8_t*>(res.dir_entry) -
                                                                     l.pe_size_leanified - size_leanified);
      res.dir_entry->OffsetToData -= diff;
      last_end = entry_offset + sizeof(ImageResourceDataEntry);
    }

    res.entry = reinterpret_cast<ImageResourceDataEntry*>(reinterpret_cast<uint8_t*>(res.entry) -
                                                          l.pe_size_leanified - size_leanified);
    ImageResourceDataEntry* entry = res.entry;

    // it seems some of the resource has to be aligned to 4 bytes in order to work
    // only align the resource if it is aligned before
    if ((entry->OffsetToData & 3) == 0) {
      // fill the gap with 0
      uint32_t gap = RoundUp(last_end, 4) - last_end;
      memset(fp_ - size_leanified + l.rsrc_raw_offset + last_end - l.rsrc_virtual_address - l.pe_size_leanified, 0, gap);
      last_end += gap;
    }

    size_t new_size = LeanifyFile(fp_ + l.rsrc_raw_offset + entry->OffsetToData - l.rsrc_virtual_address, entry->Size,
                                  entry->OffsetToData - last_end + l.pe_size_leanified + size_leanified, res.name,
                                  depth_ + 1);
    entry->OffsetToData = last_end;
    entry->Size = new_size;
    last_end += new_size;
  }
  l.rsrc_size_leanified = old_end - last_end;
  uint32_t rsrc_new_end = l.rsrc_raw_offset + last_end - l.rsrc_virtual_address;
  uint32_t rsrc_new_end_aligned = RoundUp(rsrc_new_end, l.optional_header->FileAlignment);
  uint32_t rsrc_correct_end_aligned =
      RoundUp(l.rsrc_raw_offset + old_end - l.rsrc_virtual_address, l.optional_header->FileAlignment);
  uint32_t rsrc_end = l.rsrc_raw_offset + rsrc_raw_size_;

  // fill the rest of rsrc with 0
  memset(fp_ - size_leanified + rsrc_new_end - l.pe_size_leanified, 0, l.rsrc_size_leanified);

  bool iat_in_rsrc =
      l.data_directories[1].VirtualAddress > l.rsrc_virtual_address &&
      l.data_directories[1].VirtualAddress + l.data_directories[1].Size <= l.rsrc_virtual_address + rsrc_raw_size_;
  // if rsrc_correct_end_aligned != rsrc_end then there are extra data in rsrc section
  if (rsrc_new_end_aligned <= rsrc_end && rsrc_correct_end_aligned == rsrc_end && !iat_in_rsrc) {
    if (rsrc_new_end_aligned > rsrc_new_end + l.rsrc_size_leanified) {
      memmove(fp_ - size_leanified + rsrc_new_end + l.rsrc_size_leanified - l.pe_size_leanified,
              fp_ + rsrc_new_end + l.rsrc_size_leanified, rsrc_new_end_aligned - rsrc_new_end - l.rsrc_size_leanified);
    }
    l.rsrc_virtual_size = rsrc_new_end - l.rsrc_raw_offset;
    l.rsrc_size_leanified = rsrc_end - rsrc_new_end_aligned;
    l.pe_size_leanified += l.rsrc_size_leanified;
    rsrc_raw_size_ = rsrc_new_end_aligned - l.rsrc_raw_offset;
  } else {
    if (rsrc_end > rsrc_new_end + l.rsrc_size_leanified) {
      memmove(fp_ - size_leanified + rsrc_new_end + l.rsrc_size_leanified - l.pe_size_leanified,
              fp_ + rsrc_new_end + l.rsrc_size_leanified, rsrc_end - rsrc_new_end - l.rsrc_size_leanified);
    }
    l.rsrc_size_leanified = 0;
  }
  if (l.reloc_raw_size && l.reloc_raw_offset > l.rsrc_raw_offset) {
    memmove(fp_ - size_leanified + rsrc_end - l.pe_size_leanified, fp_ + rsrc_end, l.reloc_raw_offset - rsrc_end);
    memmove(fp_ - size_leanified + l.reloc_raw_offset - l.pe_size_leanified, fp_ + reloc_end, size_ - reloc_end);
    l.pe_size_leanified += l.reloc_raw_size;
  } else {
    memmove(fp_ - size_leanified + rsrc_end - l.pe_size_leanified, fp_ + rsrc_end, size_ - rsrc_end);
  }
}

// Updates the section table and the data directories for the removed relocation section and the shrunk
// headers and resource section.
void Pe::UpdateSectionTableAndDirectories(const Layout& l, int rsrc_decrease_size) {
  VerbosePrint("Update Section Table.");

  for (int i = 0; i < l.image_file_header->NumberOfSections; i++) {
    if (l.section_table[i].VirtualAddress > l.reloc_virtual_address) {
      l.section_table[i].VirtualAddress -= l.reloc_virtual_size;
    }
    if (l.section_table[i].VirtualAddress > l.rsrc_virtual_address) {
      l.section_table[i].VirtualAddress -= rsrc_decrease_size;
    } else if (l.section_table[i].VirtualAddress == l.rsrc_virtual_address) {
      l.section_table[i].SizeOfRawData = rsrc_raw_size_;
      l.section_table[i].VirtualSize = l.rsrc_virtual_size;
    }
    if (l.section_table[i].PointerToRawData > l.reloc_raw_offset) {
      l.section_table[i].PointerToRawData -= l.reloc_raw_size;
    }
    if (l.section_table[i].PointerToRawData > l.rsrc_raw_offset) {
      l.section_table[i].PointerToRawData -= l.rsrc_size_leanified;
    }
    if (l.section_table[i].PointerToRawData > l.header_size_aligned) {
      l.section_table[i].PointerToRawData -= l.header_size_leanified;
    }
  }

  // read NumberOfRvaAndSizes
  // this can work on both PE32 and PE32+
  uint32_t num_data_dir = ReadLE32(reinterpret_cast<const uint8_t*>(l.data_directories) - 4);
  if (num_data_dir > 16)
    num_data_dir = 16;

  // update Data Directories too
  for (uint32_t i = 0; i < num_data_dir; i++) {
    if (l.data_directories[i].VirtualAddress > l.reloc_virtual_address) {
      l.data_directories[i].VirtualAddress -= l.reloc_virtual_size;
    }
    if (l.data_directories[i].VirtualAddress >=
        l.rsrc_virtual_address + RoundUp(l.rsrc_virtual_size, l.optional_header->SectionAlignment)) {
      l.data_directories[i].VirtualAddress -= rsrc_decrease_size;
    }
  }

  // the size in Data Directory can not larger than VirtualSize in Section Table
  // but for some of the packed file, it will be much smaller
  // so only update size in Data Directory if exe is not packed by these kind of packer
  if (l.data_directories[2].Size > l.rsrc_virtual_size)
    l.data_directories[2].Size = l.rsrc_virtual_size;
}

// decrease RVA inside rsrc section
void Pe::TraverseRSRC(ImageResourceDirectory* res_dir, string name /*= ""*/, const uint32_t move_size /*= 0*/) {
  ImageResourceDirectoryEntry* entry = (ImageResourceDirectoryEntry*)((char*)res_dir + sizeof(ImageResourceDirectory));
  for (int i = 0; i < res_dir->NumberOfNamedEntries + res_dir->NumberOfIdEntries; i++) {
    string new_name;
    if (entry[i].NameIsString) {
      // the name string has a 2 byte size preceding the UNICODE string
      uint16_t len = ReadLE16(rsrc_ + entry[i].NameOffset);
      new_name = name + Utf16LeToUtf8(rsrc_ + entry[i].NameOffset + 2, len * 2);
    } else if (name.empty() && entry[i].Name < sizeof(resource_types) / sizeof(string) &&
               !resource_types[entry[i].Name].empty()) {
      // use Predefined Resource Types string instead of an ID
      new_name = resource_types[entry[i].Name];
    } else {
      new_name = name + std::to_string(entry[i].Name);
    }

    if (entry[i].OffsetToDirectory > rsrc_raw_size_) {
      LogError("Invalid resource address!");
      return;
    }
    if (entry[i].DataIsDirectory) {
      TraverseRSRC(reinterpret_cast<ImageResourceDirectory*>(rsrc_ + entry[i].OffsetToDirectory), new_name + '/',
                   move_size);
    } else {
      WriteLE32(rsrc_ + entry[i].OffsetToData, ReadLE32(rsrc_ + entry[i].OffsetToData) - move_size);
      // remember the address to Leanify resource file later
      rsrc_data_.push_back(
          { reinterpret_cast<ImageResourceDataEntry*>(rsrc_ + entry[i].OffsetToData), &entry[i], new_name });
    }
  }
}

bool Pe::IsRSRCValid(uint32_t rsrc_virtual_address, uint32_t rsrc_virtual_size) {
  uint32_t prev_end = 0;
  for (const RsrcEntry& entry : rsrc_data_) {
    uint32_t offset = entry.entry->OffsetToData;
    uint32_t size = entry.entry->Size;

    if (offset < rsrc_virtual_address || offset > rsrc_virtual_address + rsrc_virtual_size)
      return false;
    if (offset - rsrc_virtual_address + size > rsrc_raw_size_)
      return false;
    if (prev_end > offset)
      return false;
    prev_end = offset + size;
  }
  return true;
}

bool Pe::IsResourceDirectoryValid(const uint8_t* rsrc, uint32_t rsrc_size, uint32_t dir_offset, int depth) const {
  // The resource tree normally has 3 levels (type / name / language); anything much deeper is malformed or a cycle.
  if (depth > 8)
    return false;
  if (static_cast<uint64_t>(dir_offset) + sizeof(ImageResourceDirectory) > rsrc_size)
    return false;
  const auto* dir = reinterpret_cast<const ImageResourceDirectory*>(rsrc + dir_offset);
  uint64_t num_entries = static_cast<uint64_t>(dir->NumberOfNamedEntries) + dir->NumberOfIdEntries;
  uint64_t entries_offset = static_cast<uint64_t>(dir_offset) + sizeof(ImageResourceDirectory);
  if (entries_offset + num_entries * sizeof(ImageResourceDirectoryEntry) > rsrc_size)
    return false;
  const auto* entries = reinterpret_cast<const ImageResourceDirectoryEntry*>(rsrc + entries_offset);
  for (uint64_t i = 0; i < num_entries; i++) {
    const ImageResourceDirectoryEntry& entry = entries[i];
    if (entry.NameIsString) {
      if (static_cast<uint64_t>(entry.NameOffset) + 2 > rsrc_size)
        return false;
      uint16_t len;
      memcpy(&len, rsrc + entry.NameOffset, sizeof(len));
      if (static_cast<uint64_t>(entry.NameOffset) + 2 + len * 2ull > rsrc_size)
        return false;
    }
    if (entry.DataIsDirectory) {
      // A subdirectory always lies after its parent's entries; requiring that also rules out cycles.
      if (entry.OffsetToDirectory < entries_offset + num_entries * sizeof(ImageResourceDirectoryEntry))
        return false;
      if (!IsResourceDirectoryValid(rsrc, rsrc_size, entry.OffsetToDirectory, depth + 1))
        return false;
    } else if (static_cast<uint64_t>(entry.OffsetToData) + sizeof(ImageResourceDataEntry) > rsrc_size) {
      return false;
    }
  }
  return true;
}

uint32_t Pe::FirstSectionOffset(const ImageFileHeader* image_file_header,
                                const ImageOptionalHeader* optional_header) const {
  const auto* section_table = reinterpret_cast<const ImageSectionHeader*>(
      reinterpret_cast<const uint8_t*>(optional_header) + image_file_header->SizeOfOptionalHeader);
  uint32_t first = optional_header->SizeOfHeaders;
  for (int i = 0; i < image_file_header->NumberOfSections; i++) {
    if (section_table[i].SizeOfRawData && section_table[i].PointerToRawData < first)
      first = section_table[i].PointerToRawData;
  }
  return static_cast<uint32_t>(std::min<size_t>(first, size_));
}

bool Pe::HeaderAreaHoldsOtherData(const ImageFileHeader* image_file_header,
                                  const ImageOptionalHeader* optional_header, size_t headers_end) const {
  const auto* section_table = reinterpret_cast<const ImageSectionHeader*>(
      reinterpret_cast<const uint8_t*>(optional_header) + image_file_header->SizeOfOptionalHeader);
  for (int i = 0; i < image_file_header->NumberOfSections; i++) {
    if (memcmp(section_table[i].Name, "UPX", 3) == 0)
      return true;
  }
  const uint32_t first_section = FirstSectionOffset(image_file_header, optional_header);
  return first_section > headers_end &&
         std::any_of(fp_ + headers_end, fp_ + first_section, [](uint8_t b) { return b != 0; });
}

bool Pe::IsSafeToModify(const ImageFileHeader* image_file_header, const ImageOptionalHeader* optional_header) const {
  const bool pe32 = optional_header->Magic == 0x10B;
  const uint32_t data_directories_offset = pe32 ? 0x60 : 0x70;
  const uint32_t num_data_dir = ReadLE32(reinterpret_cast<const uint8_t*>(optional_header) + data_directories_offset - 4);
  // Leanify() uses directory 1 (import), 2 (resource), 4 (security) and 5 (base relocation).
  if (num_data_dir < 6 ||
      data_directories_offset + 6 * sizeof(ImageDataDirectory) > image_file_header->SizeOfOptionalHeader) {
    VerbosePrint("PE has too few data directories, skip.");
    return false;
  }
  const auto* data_directories = reinterpret_cast<const ImageDataDirectory*>(
      reinterpret_cast<const uint8_t*>(optional_header) + data_directories_offset);

  // The certificate table is addressed by file offset and covers a hash of the file: any change invalidates it.
  if (data_directories[4].VirtualAddress != 0 && data_directories[4].Size != 0) {
    VerbosePrint("PE is signed (Authenticode), skip.");
    return false;
  }

  if (optional_header->SizeOfHeaders > size_) {
    VerbosePrint("PE SizeOfHeaders out of range, skip.");
    return false;
  }

  const auto* section_table = reinterpret_cast<const ImageSectionHeader*>(
      reinterpret_cast<const uint8_t*>(optional_header) + image_file_header->SizeOfOptionalHeader);
  uint64_t raw_end = optional_header->SizeOfHeaders;
  const ImageSectionHeader* rsrc_section = nullptr;
  for (int i = 0; i < image_file_header->NumberOfSections; i++) {
    const ImageSectionHeader& section = section_table[i];
    uint64_t end = static_cast<uint64_t>(section.PointerToRawData) + section.SizeOfRawData;
    if (section.SizeOfRawData && end > size_) {
      VerbosePrint("PE section out of file range, skip.");
      return false;
    }
    if (section.SizeOfRawData && end > raw_end)
      raw_end = end;
    if (data_directories[2].VirtualAddress && section.VirtualAddress == data_directories[2].VirtualAddress)
      rsrc_section = &section;
  }

  // Section data must not overlap the headers or other sections: the rewrite moves the regions between them and
  // computes those lengths with unsigned subtraction. (SizeOfHeaders itself is not checked against the sections:
  // packers such as UPX set it too large, and Leanify() corrects it.)
  {
    const uint64_t headers_end = reinterpret_cast<const uint8_t*>(section_table + image_file_header->NumberOfSections) -
                                 fp_;
    std::vector<std::pair<uint64_t, uint64_t>> ranges;
    for (int i = 0; i < image_file_header->NumberOfSections; i++) {
      if (section_table[i].SizeOfRawData)
        ranges.emplace_back(section_table[i].PointerToRawData,
                            static_cast<uint64_t>(section_table[i].PointerToRawData) + section_table[i].SizeOfRawData);
    }
    std::sort(ranges.begin(), ranges.end());
    uint64_t previous_end = headers_end;
    for (const auto& [start, end] : ranges) {
      if (start < previous_end) {
        VerbosePrint("PE sections overlap the headers or each other, skip.");
        return false;
      }
      previous_end = end;
    }
  }

  // Data after the last section (installer payloads, self-extracting archives, COFF symbol tables) is often located
  // through absolute file offsets stored elsewhere; moving it would break the file.
  if (raw_end < size_) {
    VerbosePrint("PE has data appended after the last section, skip.");
    return false;
  }

  if (rsrc_section && rsrc_section->SizeOfRawData &&
      !IsResourceDirectoryValid(fp_ + rsrc_section->PointerToRawData, rsrc_section->SizeOfRawData, 0, 0)) {
    VerbosePrint("PE resource directory is malformed, skip.");
    return false;
  }
  return true;
}
