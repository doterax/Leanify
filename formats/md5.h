#ifndef FORMATS_MD5_H_
#define FORMATS_MD5_H_

#include <array>
#include <cstddef>
#include <cstdint>

// MD5 (RFC 1321). Only for checksums a file format requires, such as the /CheckSum of a PDF embedded file; not for
// anything that needs collision resistance.
std::array<uint8_t, 16> Md5(const uint8_t* data, size_t size);

#endif  // FORMATS_MD5_H_
